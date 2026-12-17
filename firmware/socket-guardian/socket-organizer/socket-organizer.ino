#include <Arduino.h>
#include <Wire.h>
#include <math.h>
#include <Adafruit_NeoPixel.h>
#include <ESP_I2S.h>
#include <Preferences.h>
#include <LittleFS.h>
#include <WiFi.h>
#include <driver/spi_master.h>
#include <esp_heap_caps.h>
#include "tack_pcm.h"
#include "place_pcm.h"
#include "custom_celebrations_pcm.h"
#include "wave_settings.h"
#include "startup_themes.h"
#include "missing_pulse.h"

// Workshop build: the gitignored workshop_wifi.h (Wi-Fi networks + the
// workshop OTA/AP password) switches on Wi-Fi, OTA, telnet and the web tools
// (workshop_net.h). Without it this is the release build for customers:
// USB serial + BLE only, no credentials in the image.
#if __has_include("workshop_wifi.h")
#define WORKSHOP_BUILD 1
#include <ESPmDNS.h>
#include <ArduinoOTA.h>
#include <WebServer.h>
#include "workshop_wifi.h"
const char *const HOSTNAME = "socket-organizer";
const char *const AP_SSID = "socket-organizer";
void startWifi();
void scanWifi();
#endif

// Socket Organizer: 12 inductive socket sensors + one RGBW status LED each.

constexpr uint8_t SDA_PIN = 6;
constexpr uint8_t SCL_PIN = 7;
constexpr uint8_t TCA_ADDR = 0x70;
constexpr uint8_t LDC_ADDR = 0x2A;  // All LDC ADDR pins are grounded.
constexpr uint8_t LDC_COUNT = 3;
constexpr uint8_t CHANNELS_PER_LDC = 4;
constexpr uint8_t SENSOR_COUNT = LDC_COUNT * CHANNELS_PER_LDC;
constexpr uint8_t USER_LED_PIN = 8;  // WeAct blue LED, active-low.
constexpr uint8_t USER_LED_ON = LOW;
constexpr uint8_t USER_LED_OFF = HIGH;
constexpr uint8_t LED_PIN = 10;
constexpr uint8_t LED_COUNT = 12;
constexpr uint8_t DEFAULT_LED_BRIGHTNESS = 255;
constexpr uint8_t I2S_BCLK_PIN = 3;
constexpr uint8_t I2S_LRC_PIN = 4;
constexpr uint8_t I2S_DOUT_PIN = 5;
constexpr uint32_t AUDIO_SAMPLE_RATE = 48000;
// Speaker: 1511 rectangular micro speaker, 8 ohm, 1 W. The MAX98357A breakout
// sits at its default 9 dB gain, so 0 dBFS is 2.1 dBV + 9 dB = 3.6 Vrms, which
// clips on the ~4.6 V rail (>1.3 W into 8 ohm). 1 W is 2.83 Vrms = -2.1 dBFS,
// so volume 255 maps to a 0.79 FS peak: a full-scale sine is then 1 W.
constexpr int32_t SPEAKER_PEAK_LIMIT = 25900;
constexpr uint8_t DEFAULT_SOUND_VOLUME = 51;    // 20% (place, remove, celebration)
constexpr uint8_t DEFAULT_STARTUP_VOLUME = 153; // 60% (power-on greeting)
// Web-uploaded clips are 24 kHz mono and upsampled 2x on playback.
constexpr uint32_t CLIP_SAMPLE_RATE = AUDIO_SAMPLE_RATE / 2;
constexpr size_t MAX_CLIP_SAMPLES = CLIP_SAMPLE_RATE;  // 1 s, 48 kB; two slots fit in heap.
constexpr size_t CLIP_HEAP_RESERVE = 24 * 1024;
constexpr uint8_t SOUND_MISSING_THRESHOLD = 40;
constexpr uint8_t SOUND_PRESENT_THRESHOLD = 95;
constexpr uint16_t SOCKET_ARRIVAL_ON_MS = 200;
constexpr uint16_t SOCKET_ARRIVAL_BLINK_MS = 120;
constexpr uint16_t SOCKET_ARRIVAL_HOLD_MS = 200;
constexpr uint16_t SOCKET_ARRIVAL_MS =
    SOCKET_ARRIVAL_ON_MS + SOCKET_ARRIVAL_BLINK_MS + SOCKET_ARRIVAL_HOLD_MS;
// Saved editor settings and an immutable snapshot for the current playback.
WaveSettings waveSettings;
WaveSettings activeWave;
bool wavePreviewPaused = false;
uint32_t wavePreviewElapsedMs = 0;
bool waveFadeStartLogged = false;
bool waveFadeEndLogged = false;
// Place/remove clips play transposed per socket, left (4) to right (13) up a
// major scale like piano keys; offsets are semitones from the recorded pitch.
constexpr int8_t SOCKET_SEMITONES[12] = { -9, -7, -5, -4, -2, 0, 2, 3, 5, 7, 8, 10 };
constexpr uint32_t DETECTION_FLOOR = 20000;
constexpr uint8_t DETECTION_NOISE_MULTIPLIER = 8;

constexpr uint16_t RCOUNT = 0x04D6;
constexpr uint16_t SETTLECOUNT = 0x000A;
constexpr uint16_t CLOCK_DIVIDERS = 0x1002;  // FIN /1, internal reference /2.
constexpr uint8_t DEFAULT_DRIVE_CODE = 31;


// Indexed by LDC/chip channel, not physical left-to-right position. The PCB's
// planar tank routing maps each physical quad [west..east] to channels [2,3,0,1].
const char *const SOCKET_LABELS[SENSOR_COUNT] = {
  "5", "5.5", "4", "4.5", "8", "9", "6", "7", "12", "13", "10", "11"
};
const char *const PHYSICAL_LABELS[SENSOR_COUNT] = {
  "4", "4.5", "5", "5.5", "6", "7", "8", "9", "10", "11", "12", "13"
};

// Physical LEDs D1..D12 are left-to-right sockets 4..13. This maps each
// physical position to the corresponding sensor index above.
constexpr uint8_t PHYSICAL_TO_SENSOR[SENSOR_COUNT] = {
  2, 3, 0, 1, 6, 7, 4, 5, 10, 11, 8, 9
};

// Bench calibration 2026-10-20 (new socket set, refit rack). Sensor-index order
// matches SOCKET_LABELS; missing arrays are physical left-to-right order (4..13 mm).
constexpr uint32_t DEFAULT_EMPTY[SENSOR_COUNT] = {
  42963919, 63022875, 58700413, 52402289, 63882974, 52450235,
  52344816, 43301117, 52724499, 43426677, 43250530, 63907921
};
constexpr uint32_t DEFAULT_EMPTY_RANGE[SENSOR_COUNT] = {
  5695, 27124, 7414, 11912, 9046, 8105,
  29766, 7658, 13806, 7877, 10510, 12268
};
constexpr uint32_t DEFAULT_FULL[SENSOR_COUNT] = {
  43111059, 63444196, 58951241, 52648250, 64248076, 52853593,
  52852036, 43738903, 52933449, 43750806, 43490781, 64181794
};
constexpr uint32_t DEFAULT_FULL_RANGE[SENSOR_COUNT] = {
  5446, 19106, 5450, 12100, 11359, 11102,
  27119, 8189, 10982, 7886, 8790, 12530
};
constexpr uint32_t DEFAULT_MISSING_DIRECT[SENSOR_COUNT] = {
  58711686, 52405619, 42966979, 63029341, 52353701, 43310250,
  63905258, 52461228, 43263879, 63914999, 52731639, 43429751
};
constexpr uint32_t DEFAULT_MISSING_DIRECT_RANGE[SENSOR_COUNT] = {
  6779, 7942, 5427, 19517, 24473, 11592,
  12914, 9277, 8967, 19049, 10655, 7879
};

uint32_t baseline[SENSOR_COUNT] = {};
uint32_t baselineNoise[SENSOR_COUNT] = {};  // Peak-to-peak span while zeroing.
bool baselineValid = false;
bool sensorsInitialized = false;
bool streaming = false;
bool detectionDisplayEnabled = true;
bool rainbowMode = true;
bool otaInProgress = false;
bool audioReady = false;
bool soundEnabled = true;
uint8_t selectedStartup = DEFAULT_STARTUP;  // Power-on greeting theme, 0 = none.
extern bool klLights;                        // karbo_ble.h
void klLoadDeviceSettings();
volatile uint8_t soundVolume = DEFAULT_SOUND_VOLUME;  // Legacy mirror of placeVolume.
volatile uint8_t placeVolume = DEFAULT_SOUND_VOLUME;
volatile uint8_t removeVolume = DEFAULT_SOUND_VOLUME;
volatile uint8_t celebrationVolume = DEFAULT_SOUND_VOLUME;
volatile uint8_t startupVolume = DEFAULT_STARTUP_VOLUME;
constexpr uint8_t PLACE_SOUND_COUNT = 1;    // 0 none, 1 chime
constexpr uint8_t REMOVE_SOUND_COUNT = 1;   // 0 none, 1 tack
constexpr uint8_t DEFAULT_PLACE_SOUND = 1;  // Chime
constexpr uint8_t DEFAULT_REMOVE_SOUND = 1; // Tack
uint8_t selectedPlaceSound = DEFAULT_PLACE_SOUND;
uint8_t selectedRemoveSound = DEFAULT_REMOVE_SOUND;
int8_t listenedSensor = 9;  // U3 channel 1 is the physical 13 mm position.
int32_t filteredDelta = 0;
bool filterValid = false;
int32_t detectionFilteredDelta[SENSOR_COUNT] = {};
uint8_t driveCode = DEFAULT_DRIVE_CODE;
uint16_t settleCount = SETTLECOUNT;
uint8_t ledBrightness = DEFAULT_LED_BRIGHTNESS;
uint8_t filmingBrightness = 100;  // Temporary output multiplier; never saved to flash.
constexpr uint8_t IDLE_OFF = 0;
constexpr uint8_t IDLE_RAINBOW = 1;
constexpr uint8_t IDLE_BACKLIGHT = 2;
constexpr uint8_t IDLE_MYSTERY = 3;  // Dark; a 12 s rainbow fades in and out every 5 min.
constexpr uint8_t IDLE_MODE_COUNT = 3;
constexpr uint32_t MYSTERY_PERIOD_MS = 300000;
constexpr uint32_t MYSTERY_SHOW_MS = 12000;
constexpr uint32_t MYSTERY_FADE_IN_MS = 3000;
constexpr uint32_t MYSTERY_FADE_OUT_MS = 4000;
constexpr uint8_t DEFAULT_IDLE_MODE = IDLE_OFF;
constexpr uint32_t DEFAULT_IDLE_COLOR = 0xFFFFFF;  // Warm white W die on SK6812
uint8_t idleMode = DEFAULT_IDLE_MODE;
uint32_t idleColor = DEFAULT_IDLE_COLOR;
// Idle light level, 0-255 of full LED output, before the global brightness.
constexpr uint8_t DEFAULT_IDLE_BRIGHTNESS = 56;
uint8_t idleBrightness = DEFAULT_IDLE_BRIGHTNESS;
uint32_t idleStartedMs = 0;
uint32_t lastPrintMs = 0;
uint32_t lastRainbowMs = 0;
uint16_t rainbowPhase = 0;
uint32_t socketArrivalStartedMs[SENSOR_COUNT] = {};
uint32_t socketMissingSinceMs[SENSOR_COUNT] = {};
// Missing-socket pulse: `pulse` is live (possibly unsaved web edits),
// `savedPulse` what is in flash. A demo shows the pulse on every LED.
PulseSettings pulse;
PulseSettings savedPulse;
uint32_t pulseDemoUntilMs = 0;
uint16_t pulseDemoMask = 0;  // Physical positions shown as missing in the demo.
uint32_t pulseDemoSinceMs[SENSOR_COUNT] = {};
uint8_t mostMissing = 0;  // Peak missing count since all sockets were last present.
uint32_t celebrationStartedMs = 0;  // When the final socket of a big return landed.
int8_t lastSocketPlacedPhysical = -1;
uint32_t sampleNumber = 0;
String inputLine;

struct CaptureStats {
  bool valid = false;
  uint8_t sensor = 0;
  uint16_t samples = 0;
  double mean = 0;
  double stddev = 0;
  uint32_t minimum = 0;
  uint32_t maximum = 0;
  uint16_t amplitudeWarnings = 0;
};

struct VectorCapture {
  bool valid = false;
  uint32_t mean[SENSOR_COUNT] = {};
  uint32_t range[SENSOR_COUNT] = {};
};

enum WizardPhase : uint8_t {
  WIZARD_IDLE,
  WIZARD_WAIT_EMPTY,
  WIZARD_WAIT_FULL,
  WIZARD_WAIT_MISSING
};

CaptureStats emptyCapture;
VectorCapture wizardEmpty;
VectorCapture wizardFull;
VectorCapture wizardMissing[SENSOR_COUNT];
VectorCapture pendingCalCapture;
uint8_t pendingCalKind = 0;  // 0 none, 1 empty (from cal.empty), 2 full (from cal.full)
WizardPhase wizardPhase = WIZARD_IDLE;
uint8_t wizardMissingPhysical = 0;
bool guidedCalibrationValid = false;
bool calibrationSaved = false;  // This board's own calibration is in flash (not firmware defaults).

enum SocketAudioState : uint8_t {
  SOCKET_AUDIO_UNKNOWN,
  SOCKET_AUDIO_MISSING,
  SOCKET_AUDIO_PRESENT
};
SocketAudioState socketAudioState[SENSOR_COUNT] = {};

Adafruit_NeoPixel pixels(LED_COUNT, LED_PIN, NEO_GRBW + NEO_KHZ800);

I2SClass audioI2S;
QueueHandle_t soundQueue = nullptr;
SemaphoreHandle_t clipMutex = nullptr;

enum SoundSlot : uint8_t { SOUND_TACK, SOUND_PREVIEW, SOUND_PLACE, SOUND_REMOVE, SOUND_SLOT_COUNT };
const char *const SOUND_SLOT_NAMES[SOUND_SLOT_COUNT] = { "tack", "preview", "place", "remove" };
constexpr uint8_t SOUND_STARTUP = 0xFF;  // Power-on greeting; theme in `semitones` (startup_themes.h).
constexpr uint8_t SOUND_WAVE = 0xF9;     // Soft swell beneath the expanding white light.
constexpr uint8_t SOUND_TWINKLE = 0xFD;    // Celebration 2: bell notes across the rack.
constexpr uint8_t SOUND_FIREWORKS = 0xFC;  // Celebration 3.
constexpr uint8_t SOUND_FANFARE = 0xFB;    // Celebration 4.
constexpr uint8_t SOUND_GLISSANDO = 0xFA;  // Celebration 5: place sound up, down, chord.
constexpr uint8_t SOUND_BEEP = 0xF8;       // Test tone (`beep`): a pure sine to find in a recording.
constexpr uint8_t SOUND_MISSION = 0xF7;    // Celebration 7: Mission Passed.
constexpr uint8_t SOUND_POWERCELL = 0xF6;  // Celebration 8: Power Cell.
constexpr uint8_t SOUND_SABER = 0xF5;      // Celebration 9: Lightsaber.
constexpr uint8_t SOUND_GREET = 0xF4;      // Synchronized multi-rack greet arpeggio.

// Every time the rack is full again, one celebration plays after the final
// socket's arrival flash (unless set to None); a lifted socket stops it.
// 0 random, 1 wave -> rainbow, 2 twinkle, 3 fireworks, 4 fanfare, 5 glissando (Piano), 6 none,
// 7 mission passed, 8 power cell, 9 lightsaber.
constexpr uint8_t CELEBRATION_COUNT = 5;
constexpr uint8_t CELEBRATION_NONE = 6;
constexpr uint8_t CELEBRATION_MAX = 9;
// Twinkle: one bell per socket in a playful order, then a soft three-note chord.
constexpr uint32_t TWINKLE_MS = 3600;
constexpr uint8_t TWINKLE_NOTE_COUNT = 12;
constexpr uint16_t TWINKLE_NOTE_MS[TWINKLE_NOTE_COUNT] = { 0, 150, 290, 430, 560, 700, 830, 970, 1100, 1240, 1370, 1510 };
constexpr uint8_t TWINKLE_NOTE_LED[TWINKLE_NOTE_COUNT] = { 5, 9, 2, 7, 11, 4, 0, 8, 3, 10, 6, 1 };
constexpr uint16_t TWINKLE_CHORD_MS = 1800;
constexpr uint8_t TWINKLE_CHORD_LEDS[3] = { 4, 7, 11 };
// Major pentatonic up the rack from C5, so a socket's bell is higher to the right.
constexpr uint8_t TWINKLE_SEMITONES[12] = { 0, 2, 4, 7, 9, 12, 14, 16, 19, 21, 24, 26 };
constexpr uint32_t FIREWORKS_MS = 5500;
constexpr uint8_t FIREWORK_COUNT = 3;
constexpr uint16_t FIREWORK_LAUNCH_MS[FIREWORK_COUNT] = { 0, 1500, 3000 };
constexpr uint16_t FIREWORK_WHISTLE_MS = 700;
constexpr uint32_t FANFARE_MS = 3000;
constexpr uint16_t FANFARE_HOLD_START_MS = 860;   // last note
constexpr uint16_t FANFARE_HOLD_END_MS = 1960;
constexpr uint32_t GLISSANDO_MS = 3600;
constexpr uint16_t GLISSANDO_STEP_MS = 70;
constexpr uint16_t GLISSANDO_DOWN_MS = 900;
constexpr uint16_t GLISSANDO_CHORD_MS = 1900;
constexpr uint8_t GLISSANDO_CHORD[] = { 0, 4, 7, 11 };
uint8_t celebrationKind = 1;
constexpr uint8_t DEFAULT_CELEBRATION = 4;  // Fanfare.
uint8_t selectedCelebration = DEFAULT_CELEBRATION;  // 0 = random; persisted for automatic completion.
bool manualCelebration = false;
bool celebrationSoundQueued = false;
int8_t fireworkBurst[FIREWORK_COUNT] = {};
uint16_t fireworkHue[FIREWORK_COUNT] = {};
// A synth plays while soundGeneration still equals the value it was queued with;
// stopping a celebration bumps it.
volatile uint32_t soundGeneration = 0;

struct SoundClip {
  int16_t *data = nullptr;
  size_t samples = 0;
};
SoundClip clips[SOUND_SLOT_COUNT];  // place/remove persist in LittleFS and fall back to tack.
bool clipStorageReady = false;


#ifdef WORKSHOP_BUILD
WiFiServer telnetServer(23);
WiFiClient telnetClient;
#endif

class DualOut : public Print {
 public:
  size_t write(uint8_t c) override {
    Serial.write(c);
#ifdef WORKSHOP_BUILD
    if (telnetClient && telnetClient.connected()) telnetClient.write(c);
#endif
    return 1;
  }
  size_t write(const uint8_t *buffer, size_t size) override {
    Serial.write(buffer, size);
#ifdef WORKSHOP_BUILD
    if (telnetClient && telnetClient.connected()) telnetClient.write(buffer, size);
#endif
    return size;
  }
};

DualOut Out;

void printWelcome();
void handleLine(String line);
void updateDetectionDisplay(bool force = false);
void updateRainbow(bool force = false, uint8_t opacity = 255);
void klNoteStrength(const uint8_t strength[SENSOR_COUNT]);

// Drive the 12 SK6812 RGBW LEDs via SPI2 + GDMA instead of Adafruit_NeoPixel's
// RMT driver. On single-core ESP32-C3, RMT has no DMA and only a 48-symbol
// FIFO (1.5 RGBW LEDs) at low interrupt priority, so NimBLE radio ISRs starve
// RMT refills mid-frame and cause random single-frame LED flickers. SPI2 + GDMA
// clocks out the entire 244-byte frame purely in hardware with zero CPU
// interrupts (3.2 MHz = 312.5 ns/bit: 0 -> 0b1000 = 0.31/0.94 us, 1 -> 0b1100
// = 0.625/0.625 us, plus 10 us LOW lead-in and 120 us LOW reset latch).
constexpr size_t LED_DMA_LEAD = 4;
constexpr size_t LED_DMA_DATA = LED_COUNT * 4 * 4;
constexpr size_t LED_DMA_RESET = 48;
constexpr size_t LED_DMA_BYTES = LED_DMA_LEAD + LED_DMA_DATA + LED_DMA_RESET;
spi_device_handle_t ledSpi = nullptr;
uint8_t *ledDmaBuf = nullptr;
SemaphoreHandle_t ledSpiLock = nullptr;

// 2-bit temporal dithering (4 quarter-steps per 8-bit PWM level -> effective
// 10-bit brightness) driven at 250 Hz by ledDitherTask when any channel has a
// fractional part >= 1.0. Eliminates visible stepping on low-brightness Ember,
// Ripple, and Idle animations without sub-62.5 Hz flicker.
uint16_t ledTargetQ2[LED_COUNT * 4] = {};  // GRBW order, 0..1020 (value * 4)
volatile bool ledDitherActive = false;
uint8_t ledDitherPhase = 0;

void spiTransmitLocked(const uint8_t scaled[LED_COUNT * 4]) {
  static constexpr uint8_t PAIR[4] = { 0x88, 0x8C, 0xC8, 0xCC };
  uint8_t *out = ledDmaBuf + LED_DMA_LEAD;
  for (size_t i = 0; i < LED_COUNT * 4; i++) {
    const uint8_t v = scaled[i];
    *out++ = PAIR[(v >> 6) & 3];
    *out++ = PAIR[(v >> 4) & 3];
    *out++ = PAIR[(v >> 2) & 3];
    *out++ = PAIR[v & 3];
  }
  spi_transaction_t t = {};
  t.length = LED_DMA_BYTES * 8;
  t.tx_buffer = ledDmaBuf;
  spi_device_transmit(ledSpi, &t);
}

void buildDitherFrame(const uint16_t q2[LED_COUNT * 4], uint8_t phase,
                      uint8_t out[LED_COUNT * 4]) {
  // 4-phase Bayer thresholds: frac=1 -> 62.5 Hz, frac=2 -> 125 Hz, frac=3 -> 62.5 Hz.
  static constexpr uint8_t BAYER4[4] = { 0, 2, 1, 3 };
  for (uint8_t led = 0; led < LED_COUNT; led++) {
    const uint8_t threshold = BAYER4[(phase + led) & 3];
    for (uint8_t c = 0; c < 4; c++) {
      const uint16_t q = q2[led * 4 + c];
      if (q < 4) {
        // Never dither 0 <-> 1 (infinite contrast looks like shimmer).
        out[led * 4 + c] = q >= 2 ? 1 : 0;
      } else {
        const uint8_t base = q >> 2;
        const uint8_t frac = q & 3;
        const uint16_t v = base + (threshold < frac ? 1 : 0);
        out[led * 4 + c] = v > 255 ? 255 : (uint8_t)v;
      }
    }
  }
}

void ledDitherTask(void *) {
  TickType_t lastWake = xTaskGetTickCount();
  uint8_t frame[LED_COUNT * 4];
  while (true) {
    if (ledSpi && ledDitherActive) {
      xSemaphoreTake(ledSpiLock, portMAX_DELAY);
      if (ledDitherActive) {
        ledDitherPhase = (ledDitherPhase + 1) & 3;
        buildDitherFrame(ledTargetQ2, ledDitherPhase, frame);
        spiTransmitLocked(frame);
      }
      xSemaphoreGive(ledSpiLock);
      vTaskDelayUntil(&lastWake, pdMS_TO_TICKS(4));  // 250 Hz
    } else {
      vTaskDelay(pdMS_TO_TICKS(12));
      lastWake = xTaskGetTickCount();
    }
  }
}

bool initLedSpi() {
  ledSpiLock = xSemaphoreCreateMutex();
  ledDmaBuf = (uint8_t *)heap_caps_calloc(LED_DMA_BYTES, 1, MALLOC_CAP_DMA);
  if (!ledSpiLock || !ledDmaBuf) return false;
  spi_bus_config_t bus = {};
  bus.mosi_io_num = LED_PIN;
  bus.miso_io_num = -1;
  bus.sclk_io_num = -1;
  bus.quadwp_io_num = -1;
  bus.quadhd_io_num = -1;
  bus.max_transfer_sz = LED_DMA_BYTES;
  if (spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO) != ESP_OK) return false;
  spi_device_interface_config_t dev = {};
  dev.clock_speed_hz = 3200000;  // 80 MHz / 25 = 3.2 MHz exact (312.5 ns/bit)
  dev.mode = 0;
  dev.spics_io_num = -1;
  dev.queue_size = 1;
  if (spi_bus_add_device(SPI2_HOST, &dev, &ledSpi) != ESP_OK) {
    ledSpi = nullptr;
    return false;
  }
  xTaskCreate(ledDitherTask, "led", 2048, nullptr, 2, nullptr);
  return true;
}

void spiShowBytes(const uint8_t scaled[LED_COUNT * 4]) {
  xSemaphoreTake(ledSpiLock, portMAX_DELAY);
  ledDitherActive = false;
  spiTransmitLocked(scaled);
  xSemaphoreGive(ledSpiLock);
}

inline uint16_t floatToQ2(float v) {
  if (v <= 0.0f) return 0;
  if (v >= 255.0f) return 255 * 4;
  return (uint16_t)(v * 4.0f + 0.5f);
}

// High-precision GRBW frame (each channel in 0..1020 quarter-LSB units, already
// brightness-scaled). Enables 250 Hz temporal dithering when fractional values
// >= 1.0 are present; falls back cleanly to static output when exact integers.
uint16_t lastSentQ2[LED_COUNT * 4] = {};
bool lastSentQ2Valid = false;
uint32_t lastSentQ2Ms = 0;

void showPixelsFine(const uint16_t grbwQ2[LED_COUNT * 4], bool force = false) {
  uint16_t scaledQ2[LED_COUNT * 4];
  bool needsDither = false;
  for (size_t i = 0; i < LED_COUNT * 4; i++) {
    uint16_t q = filmingBrightness == 100
        ? grbwQ2[i]
        : (uint16_t)((uint32_t)grbwQ2[i] * filmingBrightness / 100);
    if (q > 255 * 4) q = 255 * 4;
    scaledQ2[i] = q;
    if (q >= 4 && (q & 3) != 0) needsDither = true;
  }
  const uint32_t now = millis();
  if (!force && lastSentQ2Valid &&
      memcmp(scaledQ2, lastSentQ2, sizeof(scaledQ2)) == 0 &&
      (needsDither || now - lastSentQ2Ms < 2000)) {
    return;
  }
  if (ledSpi) {
    uint8_t frame[LED_COUNT * 4];
    xSemaphoreTake(ledSpiLock, portMAX_DELAY);
    memcpy(ledTargetQ2, scaledQ2, sizeof(scaledQ2));
    ledDitherActive = needsDither;
    buildDitherFrame(ledTargetQ2, ledDitherPhase, frame);
    spiTransmitLocked(frame);
    xSemaphoreGive(ledSpiLock);
  } else {
    uint8_t *raw = pixels.getPixels();
    if (raw) {
      for (size_t i = 0; i < LED_COUNT * 4; i++) raw[i] = (scaledQ2[i] + 2) >> 2;
      pixels.show();
    }
  }
  memcpy(lastSentQ2, scaledQ2, sizeof(scaledQ2));
  lastSentQ2Valid = true;
  lastSentQ2Ms = now;
}

// Scale the final RGBW bytes only during transmission, then restore them. This
// covers every display mode without accumulating rounding or losing colours at 0%.
// Skips transmission when the 48-byte frame is identical to the last one sent
// (with a 2 s safety refresh).
uint8_t lastSentPixels[LED_COUNT * 4] = {};
bool lastSentPixelsValid = false;
uint32_t lastSentPixelsMs = 0;

void showPixels(bool force = false) {
  uint8_t *frame = pixels.getPixels();
  if (!frame) return;
  uint8_t scaled[LED_COUNT * 4];
  if (filmingBrightness == 100) {
    memcpy(scaled, frame, sizeof(scaled));
  } else {
    for (size_t i = 0; i < sizeof(scaled); i++)
      scaled[i] = (uint16_t)frame[i] * filmingBrightness / 100;
  }
  const uint32_t now = millis();
  if (!force && lastSentPixelsValid && !lastSentQ2Valid &&
      memcmp(scaled, lastSentPixels, sizeof(scaled)) == 0 &&
      now - lastSentPixelsMs < 2000) {
    return;
  }
  lastSentQ2Valid = false;
  if (ledSpi) {
    spiShowBytes(scaled);
  } else if (filmingBrightness == 100) {
    pixels.show();
  } else {
    uint8_t original[LED_COUNT * 4];
    memcpy(original, frame, sizeof(original));
    memcpy(frame, scaled, sizeof(scaled));
    pixels.show();
    memcpy(frame, original, sizeof(original));
  }
  memcpy(lastSentPixels, scaled, sizeof(scaled));
  lastSentPixelsValid = true;
  lastSentPixelsMs = now;
}

void bootHeartbeat() {
  pinMode(USER_LED_PIN, OUTPUT);
  digitalWrite(USER_LED_PIN, USER_LED_OFF);
  for (uint8_t pulse = 0; pulse < 3; pulse++) {
    digitalWrite(USER_LED_PIN, USER_LED_ON);
    delay(100);
    digitalWrite(USER_LED_PIN, USER_LED_OFF);
    delay(100);
  }
}

constexpr size_t FRAMES_PER_CHUNK = 128;
int16_t audioChunk[FRAMES_PER_CHUNK * 2];
size_t audioChunkFrames = 0;

void flushAudio() {
  if (audioChunkFrames)
    audioI2S.write((uint8_t *)audioChunk, audioChunkFrames * 2 * sizeof(int16_t));
  audioChunkFrames = 0;
}

enum VolumeCategory : uint8_t { VOL_PLACE, VOL_CELEBRATION, VOL_STARTUP, VOL_IDENTIFY, VOL_REMOVE };
volatile uint8_t activeVolumeCategory = VOL_PLACE;

uint8_t currentActiveVolume() {
  switch (activeVolumeCategory) {
    case VOL_CELEBRATION: return celebrationVolume;
    case VOL_STARTUP: return startupVolume;
    case VOL_REMOVE: return removeVolume;
    case VOL_IDENTIFY: {
      uint8_t v = DEFAULT_SOUND_VOLUME;
      if (placeVolume > v) v = placeVolume;
      if (removeVolume > v) v = removeVolume;
      if (celebrationVolume > v) v = celebrationVolume;
      if (startupVolume > v) v = startupVolume;
      return v;
    }
    default: return placeVolume;
  }
}

void pushAudioFrame(int32_t sample) {
  const int16_t scaled = sample * currentActiveVolume() / 255 * SPEAKER_PEAK_LIMIT / 32767;
  audioChunk[audioChunkFrames * 2] = scaled;
  audioChunk[audioChunkFrames * 2 + 1] = scaled;
  if (++audioChunkFrames == FRAMES_PER_CHUNK) flushAudio();
}

// The recording peaks near 10700, so 3x is as loud as it gets without clipping.
constexpr int32_t TACK_GAIN = 3;

int32_t tackSample(size_t i) {
  return TACK_GAIN * (int16_t)((uint16_t)TACK_PCM[i * 2] | ((uint16_t)TACK_PCM[i * 2 + 1] << 8));
}

int16_t placeDefaultSample(size_t i) {
  return (int16_t)((uint16_t)PLACE_PCM[i * 2] | ((uint16_t)PLACE_PCM[i * 2 + 1] << 8));
}

struct SoundRequest {
  uint8_t slot;
  int8_t semitones;
  uint8_t kind;            // Built-in place/remove choice (1..5), 0 = use selected
  uint8_t volumeCategory;  // VolumeCategory
  uint32_t generation;     // synthesized celebrations / startup
  WaveSettings wave;
  uint32_t startedMs;
  uint16_t beepHz, beepMs; // SOUND_BEEP only
};

// Linear-interpolating resampler. step16 is source samples per output frame
// in 16.16 fixed point, so pitch and the source rate are both folded into it.
template <typename SampleAt>
void playResampled(size_t samples, uint32_t step16, SampleAt sampleAt) {
  for (uint32_t position = 0; (position >> 16) < samples; position += step16) {
    const size_t i = position >> 16;
    const int32_t current = sampleAt(i);
    const int32_t next = i + 1 < samples ? sampleAt(i + 1) : 0;
    pushAudioFrame(current + ((int64_t)(next - current) * (position & 0xFFFF) >> 16));
  }
}

uint32_t pitchStep16(uint32_t sourceRate, int8_t semitones) {
  return (float)sourceRate / AUDIO_SAMPLE_RATE * powf(2.0f, semitones / 12.0f) * 65536.0f;
}

void playTack(int8_t semitones) {
  playResampled(TACK_PCM_LEN / 2, pitchStep16(AUDIO_SAMPLE_RATE, semitones), [](size_t i) {
    return tackSample(i);
  });
}

void playClip(const SoundClip &clip, int8_t semitones) {
  playResampled(clip.samples, pitchStep16(CLIP_SAMPLE_RATE, semitones),
                [&clip](size_t i) { return clip.data[i]; });
}

void playDefaultPlace(int8_t semitones) {
  playResampled(PLACE_PCM_LEN / 2, pitchStep16(CLIP_SAMPLE_RATE, semitones),
                [](size_t i) { return (int32_t)placeDefaultSample(i); });
}

// 1024-entry sine in flash, index = phase >> 22.
const int16_t *sineTable() {
  return startupSine();
}

// Bells (a sine plus a quieter inharmonic partial, the partial dying faster) on
// TWINKLE_NOTE_MS, then a chord. Envelopes update every 64 samples.
void playTwinkle(uint32_t generation) {
  constexpr uint32_t RATE = AUDIO_SAMPLE_RATE / 2;
  constexpr uint8_t VOICES = TWINKLE_NOTE_COUNT + 3;
  const int16_t *sine = sineTable();
  uint32_t startN[VOICES], step[VOICES], partialStep[VOICES];
  uint32_t phase[VOICES] = {}, partialPhase[VOICES] = {};
  int32_t amp[VOICES] = {}, partialAmp[VOICES] = {};
  for (uint8_t v = 0; v < VOICES; v++) {
    const bool chord = v >= TWINKLE_NOTE_COUNT;
    const uint8_t led = chord ? TWINKLE_CHORD_LEDS[v - TWINKLE_NOTE_COUNT] : TWINKLE_NOTE_LED[v];
    const float hz = 523.25f * powf(2, TWINKLE_SEMITONES[led] / 12.0f) / (chord ? 2 : 1);
    startN[v] = (chord ? TWINKLE_CHORD_MS : TWINKLE_NOTE_MS[v]) * RATE / 1000;
    step[v] = hz * (4294967296.0f / RATE);
    partialStep[v] = hz * 2.76f * (4294967296.0f / RATE);
  }
  const uint32_t total = TWINKLE_MS * RATE / 1000;
  for (uint32_t n = 0; n < total; n++) {
    if ((n & 63) == 0) {
      if (soundGeneration != generation) break;
      for (uint8_t v = 0; v < VOICES; v++) {
        if (n < startN[v]) { amp[v] = partialAmp[v] = 0; continue; }
        const float age = (float)(n - startN[v]) / RATE;
        const bool chord = v >= TWINKLE_NOTE_COUNT;
        const float attack = min(1.0f, age * 400);  // 2.5 ms, no click
        amp[v] = (chord ? 5200 : 6500) * attack * expf(-age * (chord ? 1.6f : 3.2f));
        partialAmp[v] = (chord ? 1200 : 2000) * attack * expf(-age * 9);
      }
    }
    int32_t mixed = 0;
    for (uint8_t v = 0; v < VOICES; v++) {
      if (!amp[v]) continue;
      mixed += (int32_t)sine[phase[v] >> 22] * amp[v] >> 15;
      mixed += (int32_t)sine[partialPhase[v] >> 22] * partialAmp[v] >> 15;
      phase[v] += step[v];
      partialPhase[v] += partialStep[v];
    }
    mixed = constrain(mixed, -32767, 32767);
    pushAudioFrame(mixed);
    pushAudioFrame(mixed);
  }
}

// Three rockets: a rising whistle each, then a bang (noise + low thump) and crackle.
void playFireworks(uint32_t generation) {
  constexpr uint32_t RATE = AUDIO_SAMPLE_RATE / 2;
  const int16_t *sine = sineTable();
  uint32_t whistlePhase[FIREWORK_COUNT] = {}, whistleStep[FIREWORK_COUNT] = {};
  uint32_t thumpPhase = 0, crackleUntil = 0, lfsr = 0xBEEFu;
  const uint32_t thumpStep = 65 * (4294967296.0f / RATE);
  int32_t bangEnv = 0, thumpEnv = 0, clickEnv = 0;
  const uint32_t whistleLen = FIREWORK_WHISTLE_MS * RATE / 1000;
  const uint32_t total = FIREWORKS_MS * RATE / 1000;
  for (uint32_t n = 0; n < total; n++) {
    if ((n & 63) == 0 && soundGeneration != generation) break;
    int32_t mixed = 0;
    for (uint8_t r = 0; r < FIREWORK_COUNT; r++) {
      const uint32_t launch = FIREWORK_LAUNCH_MS[r] * RATE / 1000;
      if (n < launch) continue;
      const uint32_t age = n - launch;
      if (age < whistleLen) {
        if ((age & 63) == 0)
          whistleStep[r] = (700 + 2300.0f * age / whistleLen) * (4294967296.0f / RATE);
        mixed += (int32_t)sine[whistlePhase[r] >> 22] * (2600 - 1600 * (int32_t)age / (int32_t)whistleLen) >> 15;
        whistlePhase[r] += whistleStep[r];
      } else if (age == whistleLen) {
        bangEnv = thumpEnv = 32767;
        crackleUntil = n + RATE * 6 / 5;
      }
    }
    lfsr = (lfsr >> 1) ^ (-(lfsr & 1u) & 0xB400u);
    const int32_t noise = (int16_t)lfsr;
    if (n < crackleUntil && ((lfsr >> 3) & 0xFF) == 0) clickEnv = 32767;
    mixed += noise * bangEnv / 32767 * 9000 >> 15;
    mixed += (int32_t)sine[thumpPhase >> 22] * thumpEnv / 32767 * 9000 >> 15;
    mixed += noise * clickEnv / 32767 * 7000 >> 15;
    thumpPhase += thumpStep;
    bangEnv -= bangEnv >> 11;
    thumpEnv -= thumpEnv >> 11;
    clickEnv -= clickEnv >> 6;
    mixed = constrain(mixed, -32767, 32767);
    pushAudioFrame(mixed);
    pushAudioFrame(mixed);
  }
}

// Level-clear jingle: square-wave G5 C6 E6 G6, E6, then a long G6 over E6 with vibrato.
void playFanfare(uint32_t generation) {
  constexpr uint32_t RATE = AUDIO_SAMPLE_RATE / 2;
  struct Note { float hz; uint16_t startMs, durMs; int32_t amp; };
  static const Note notes[] = {
    { 783.99f, 0, 110, 5000 }, { 1046.50f, 120, 110, 5000 }, { 1318.51f, 240, 110, 5000 },
    { 1567.98f, 360, 300, 5000 }, { 1318.51f, 690, 150, 5000 },
    { 1567.98f, FANFARE_HOLD_START_MS, FANFARE_HOLD_END_MS - FANFARE_HOLD_START_MS, 5000 },
    { 1318.51f, FANFARE_HOLD_START_MS, FANFARE_HOLD_END_MS - FANFARE_HOLD_START_MS, 2500 },
  };
  constexpr uint8_t NOTE_COUNT = sizeof(notes) / sizeof(notes[0]);
  uint32_t phase[NOTE_COUNT] = {};
  const uint32_t attack = RATE * 3 / 1000, release = RATE * 30 / 1000;
  const uint32_t total = (FANFARE_HOLD_END_MS + 40) * RATE / 1000;
  for (uint32_t n = 0; n < total; n++) {
    if ((n & 63) == 0 && soundGeneration != generation) break;
    int32_t mixed = 0;
    for (uint8_t i = 0; i < NOTE_COUNT; i++) {
      const uint32_t start = notes[i].startMs * RATE / 1000, len = notes[i].durMs * RATE / 1000;
      if (n < start || n >= start + len) continue;
      const uint32_t age = n - start;
      int32_t env = 32767;
      if (age < attack) env = 32767 * age / attack;
      else if (len - age < release) env = 32767 * (len - age) / release;
      float step = notes[i].hz * (4294967296.0f / RATE);
      if (notes[i].durMs > 500 && age > RATE / 5) step *= 1 + 0.012f * sinf(2 * PI * 6 * age / RATE);
      phase[i] += (uint32_t)step;
      mixed += (phase[i] < 0x80000000u ? notes[i].amp : -notes[i].amp) * env >> 15;
    }
    mixed = constrain(mixed, -32767, 32767);
    pushAudioFrame(mixed);
    pushAudioFrame(mixed);
  }
}

// The place sound up all twelve keys, back down, then a four-key chord; notes ring over
// each other rather than being queued separately.
template <typename SampleAt>
void playGlissando(size_t samples, uint32_t sourceRate, SampleAt sampleAt, uint32_t generation) {
  constexpr uint8_t CHORD_KEYS = sizeof(GLISSANDO_CHORD);
  constexpr uint8_t EVENTS = SENSOR_COUNT * 2 + CHORD_KEYS;
  uint32_t start[EVENTS], position[EVENTS] = {}, step16[EVENTS];
  for (uint8_t e = 0; e < EVENTS; e++) {
    uint8_t key;
    uint32_t ms;
    if (e < SENSOR_COUNT) { key = e; ms = e * GLISSANDO_STEP_MS; }
    else if (e < SENSOR_COUNT * 2) { key = SENSOR_COUNT * 2 - 1 - e; ms = GLISSANDO_DOWN_MS + (e - SENSOR_COUNT) * GLISSANDO_STEP_MS; }
    else { key = GLISSANDO_CHORD[e - SENSOR_COUNT * 2]; ms = GLISSANDO_CHORD_MS; }
    start[e] = ms * AUDIO_SAMPLE_RATE / 1000;
    step16[e] = pitchStep16(sourceRate, SOCKET_SEMITONES[key]);
  }
  for (uint32_t frame = 0;; frame++) {
    if ((frame & 63) == 0 && soundGeneration != generation) break;
    int32_t mixed = 0;
    bool active = false;
    for (uint8_t e = 0; e < EVENTS; e++) {
      if (frame < start[e] || (position[e] >> 16) >= samples) continue;
      active = true;
      const size_t i = position[e] >> 16;
      const int32_t current = sampleAt(i);
      const int32_t next = i + 1 < samples ? sampleAt(i + 1) : 0;
      mixed += current + ((int64_t)(next - current) * (position[e] & 0xFFFF) >> 16);
      position[e] += step16[e];
    }
    if (!active && frame >= start[EVENTS - 1]) break;
    pushAudioFrame(constrain(mixed / 2, -32767, 32767));
  }
}

// A quiet, rounded swell, without per-key attacks. Follow the same smoothstep
// motion as the white front, with an independently timed swell and fade.
void playWhiteWave(uint32_t generation, const WaveSettings &settings, uint32_t startedMs) {
  const int16_t *sine = sineTable();
  constexpr uint32_t RATE = AUDIO_SAMPLE_RATE / 2;
  // Account for a socket clip already playing when the celebration was queued.
  const uint32_t offsetMs = millis() - startedMs;
  const uint32_t duration = settings.debugMarkers ? waveTotalMs(settings) : settings.soundMs;
  if (offsetMs >= duration) return;
  const uint32_t total = (duration - offsetMs) * RATE / 1000;
  uint32_t phase = 0, step = 0, markerPhase = 0, markerStep = 0;
  int32_t amplitude = 0, markerAmplitude = 0;
  for (uint32_t frame = 0; frame < total; frame++) {
    if ((frame & 63) == 0) {
      if (soundGeneration != generation) break;
      const float elapsed = offsetMs + (float)frame * 1000 / RATE;
      const float t = min(1.0f, elapsed / settings.soundMs);
      const float waveProgress = constrain((elapsed - settings.waveStartMs) / settings.waveMs, 0.0f, 1.0f);
      const float travel = waveProgress * waveProgress * (3.0f - 2.0f * waveProgress);
      // Original volume envelope; only pitch follows the slower light motion.
      const float envelope = sinf(PI * t);
      amplitude = elapsed < settings.soundMs ? settings.soundLevel * envelope * envelope : 0;
      step = (settings.soundHz + settings.soundRiseHz * travel) * (4294967296.0f / RATE);
      markerAmplitude = 0;
      if (settings.debugMarkers) {
        for (uint8_t marker = 0; marker < 2; marker++) {
          const float age = elapsed - (marker ? waveFadeEnd(settings) : settings.fadeStartMs);
          if (age >= 0 && age < 150) {
            markerAmplitude = 5000 * sinf(PI * age / 150);
            markerStep = (marker ? 1760.0f : 880.0f) * (4294967296.0f / RATE);
          }
        }
      }
    }
    const int32_t sample = ((int32_t)sine[phase >> 22] * amplitude +
        (int32_t)sine[markerPhase >> 22] * markerAmplitude) / 32767;
    pushAudioFrame(sample);
    pushAudioFrame(sample);
    phase += step;
    markerPhase += markerStep;
  }
}

// Sine at the speaker's full level (scaled by volume), 5 ms ramps so it doesn't click.
void playBeep(uint16_t hz, uint16_t ms) {
  const int16_t *sine = startupSine();
  const uint32_t total = (uint32_t)ms * AUDIO_SAMPLE_RATE / 1000, ramp = AUDIO_SAMPLE_RATE / 200;
  const uint32_t step = (uint32_t)(hz * (4294967296.0f / AUDIO_SAMPLE_RATE));
  uint32_t phase = 0;
  for (uint32_t n = 0; n < total; n++, phase += step) {
    const uint32_t edge = min(n, total - 1 - n);
    const int32_t env = edge < ramp ? 32767 * edge / ramp : 32767;
    pushAudioFrame((int32_t)sine[phase >> 22] * env >> 15);
  }
}

static const int8_t IMA_INDEX_TABLE[16] = {
  -1, -1, -1, -1, 2, 4, 6, 8,
  -1, -1, -1, -1, 2, 4, 6, 8
};
static const int16_t IMA_STEP_TABLE[89] = {
  7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31,
  34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143,
  157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658,
  724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024,
  3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899,
  15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
};

void playProgmemAdpcm16k(const uint8_t *adpcm, size_t samples, uint32_t generation) {
  int32_t pred = 0;
  int32_t idx = 0;
  int32_t prev = 0;
  for (size_t i = 0; i < samples; i++) {
    if ((i & 63) == 0 && soundGeneration != generation) break;
    const uint8_t b = pgm_read_byte(&adpcm[i >> 1]);
    const uint8_t code = (i & 1) ? (b >> 4) : (b & 0x0F);
    const int32_t step = IMA_STEP_TABLE[idx];
    int32_t diff = step >> 3;
    if (code & 4) diff += step;
    if (code & 2) diff += step >> 1;
    if (code & 1) diff += step >> 2;
    pred = (code & 8) ? (pred - diff) : (pred + diff);
    if (pred > 32767) pred = 32767;
    else if (pred < -32768) pred = -32768;
    idx += IMA_INDEX_TABLE[code];
    if (idx < 0) idx = 0;
    else if (idx > 88) idx = 88;
    if (i > 0) {
      pushAudioFrame(prev);
      pushAudioFrame((prev * 2 + pred) / 3);
      pushAudioFrame((prev + pred * 2) / 3);
    }
    prev = pred;
  }
  if (samples > 0 && soundGeneration == generation) {
    pushAudioFrame(prev);
    pushAudioFrame((prev * 2) / 3);
    pushAudioFrame(prev / 3);
  }
}

void soundPlayerTask(void *) {
  SoundRequest request;
  while (true) {
    if (xQueueReceive(soundQueue, &request, portMAX_DELAY) != pdTRUE) continue;
    activeVolumeCategory = request.volumeCategory;
    if (currentActiveVolume() == 0) continue;
    const uint8_t slot = request.slot;
    bool played = false;
    if (slot == SOUND_STARTUP) {
      // Rendered at 24 kHz; each sample pushed twice.
      renderStartupSound(request.semitones,
                         [](int32_t sample) { pushAudioFrame(sample); pushAudioFrame(sample); },
                         [&request] { return soundGeneration != request.generation; });
      played = true;
    } else if (slot == SOUND_GREET) {
      renderGreetSound((uint8_t)request.semitones, request.kind, request.beepMs,
                       [](int32_t sample) { pushAudioFrame(sample); pushAudioFrame(sample); },
                       [&request] { return soundGeneration != request.generation; });
      played = true;
    } else if (slot == SOUND_BEEP) {
      playBeep(request.beepHz, request.beepMs);
      played = true;
    } else if (slot == SOUND_WAVE) {
      playWhiteWave(request.generation, request.wave, request.startedMs);
      played = true;
    } else if (slot == SOUND_TWINKLE) {
      playTwinkle(request.generation);
      played = true;
    } else if (slot == SOUND_FIREWORKS) {
      playFireworks(request.generation);
      played = true;
    } else if (slot == SOUND_FANFARE) {
      playFanfare(request.generation);
      played = true;
    } else if (slot == SOUND_GLISSANDO) {
      xSemaphoreTake(clipMutex, portMAX_DELAY);
      const SoundClip &place = clips[SOUND_PLACE];
      if (place.data)
        playGlissando(place.samples, CLIP_SAMPLE_RATE, [&place](size_t i) { return place.data[i]; },
                      request.generation);
      else
        playGlissando(PLACE_PCM_LEN / 2, CLIP_SAMPLE_RATE, [](size_t i) { return (int32_t)placeDefaultSample(i); },
                      request.generation);
      xSemaphoreGive(clipMutex);
      played = true;
    } else if (slot == SOUND_MISSION) {
      playProgmemAdpcm16k(GTA_MISSION_ADPCM, GTA_MISSION_PCM_SAMPLES, request.generation);
      played = true;
    } else if (slot == SOUND_POWERCELL) {
      playProgmemAdpcm16k(JAK_POWERCELL_ADPCM, JAK_POWERCELL_PCM_SAMPLES, request.generation);
      played = true;
    } else if (slot == SOUND_SABER) {
      playProgmemAdpcm16k(LIGHTSABER_ADPCM, LIGHTSABER_PCM_SAMPLES, request.generation);
      played = true;
    } else if (slot == SOUND_PLACE) {
      const uint8_t kind = request.kind ? request.kind : selectedPlaceSound;
      if (kind == 1) {
        xSemaphoreTake(clipMutex, portMAX_DELAY);
        if (clips[SOUND_PLACE].data) {
          playClip(clips[SOUND_PLACE], request.semitones);
        } else {
          playDefaultPlace(request.semitones);
        }
        played = true;
        xSemaphoreGive(clipMutex);
      }
    } else if (slot == SOUND_REMOVE) {
      const uint8_t kind = request.kind ? request.kind : selectedRemoveSound;
      if (kind == 1) {
        xSemaphoreTake(clipMutex, portMAX_DELAY);
        if (clips[SOUND_REMOVE].data) {
          playClip(clips[SOUND_REMOVE], request.semitones);
          played = true;
        }
        xSemaphoreGive(clipMutex);
      }
    } else if (slot != SOUND_TACK && slot < SOUND_SLOT_COUNT) {
      xSemaphoreTake(clipMutex, portMAX_DELAY);
      if (clips[slot].data) {
        playClip(clips[slot], request.semitones);
        played = true;
      }
      xSemaphoreGive(clipMutex);
    }
    if (!played) playTack(request.semitones);
    for (uint8_t frame = 0; frame < FRAMES_PER_CHUNK; frame++) pushAudioFrame(0);
    flushAudio();
  }
}

bool initializeAudio() {
  soundQueue = xQueueCreate(4, sizeof(SoundRequest));
  clipMutex = xSemaphoreCreateMutex();
  if (!soundQueue || !clipMutex) return false;
  audioI2S.setPins(I2S_BCLK_PIN, I2S_LRC_PIN, I2S_DOUT_PIN);
  if (!audioI2S.begin(I2S_MODE_STD, AUDIO_SAMPLE_RATE,
                      I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO))
    return false;
  return xTaskCreate(soundPlayerTask, "sound", 4096, nullptr, 2, nullptr) == pdPASS;
}

// Explicit plays (app, web, serial) ignore `sound off`; socket events respect it.
// `kind < 0` plays the saved place/remove choice; `kind == 0` is silent.
void playSound(uint8_t slot, int8_t semitones = 0, int8_t kind = -1) {
  if (!audioReady || !soundQueue || slot >= SOUND_SLOT_COUNT) return;
  // Remove (and its legacy tack slot) has its own volume (fw 1.5.4+).
  const bool removeSide = slot == SOUND_REMOVE || slot == SOUND_TACK;
  if ((removeSide ? removeVolume : placeVolume) == 0) return;
  uint8_t resolvedKind = 0;
  if (slot == SOUND_PLACE) {
    resolvedKind = kind >= 0 ? (uint8_t)kind : selectedPlaceSound;
    if (resolvedKind == 0) return;
  } else if (slot == SOUND_REMOVE) {
    resolvedKind = kind >= 0 ? (uint8_t)kind : selectedRemoveSound;
    if (resolvedKind == 0) return;
  }
  SoundRequest request = {};
  request.slot = slot;
  request.semitones = semitones;
  request.kind = resolvedKind;
  request.volumeCategory = removeSide ? VOL_REMOVE : VOL_PLACE;
  xQueueSend(soundQueue, &request, 0);
}

// Power-on greeting: the theme's sound and light show (startup_themes.h),
// together. startStartup() queues the sound and returns; the lights are drawn
// frame by frame, so BLE and serial keep answering while it plays. A new start
// restarts it (the old sound stops on the generation bump). At boot a small
// task draws the frames, because setup() is still busy bringing up BLE and the
// sensors; afterwards loop() draws them.
uint8_t startupTheme = STARTUP_OFF;
uint32_t startupStartedMs = 0;
volatile bool startupInTask = false;     // The boot task owns the LEDs.
volatile bool startupNeedsRedraw = false;  // A greeting ended; loop() restores the display.

// The identify chime: always plays (it's an explicit request), no light show.
void playHelloChime() {
  if (!audioReady || !soundQueue) return;
  SoundRequest request = {};
  request.slot = SOUND_STARTUP;
  request.semitones = CHIME_HELLO;
  request.volumeCategory = VOL_IDENTIFY;
  request.generation = ++soundGeneration;
  xQueueSend(soundQueue, &request, 0);
}

void playGreetWave(uint8_t index, uint8_t count, uint16_t delayMs) {
  if (!audioReady || !soundQueue) return;
  SoundRequest request = {};
  request.slot = SOUND_GREET;
  request.semitones = (int8_t)index;
  request.kind = count;
  request.beepMs = delayMs;
  request.volumeCategory = VOL_IDENTIFY;
  request.generation = ++soundGeneration;
  xQueueSend(soundQueue, &request, 0);
}

void startStartup(uint8_t theme) {
  if (theme == STARTUP_OFF || theme > STARTUP_COUNT) return;
  if (soundEnabled && startupVolume > 0 && audioReady && soundQueue) {
    SoundRequest request = {};
    request.slot = SOUND_STARTUP;
    request.semitones = theme;
    request.volumeCategory = VOL_STARTUP;
    request.generation = ++soundGeneration;
    xQueueSend(soundQueue, &request, 0);
  }
  startupStartedMs = millis();
  startupTheme = theme;
}

// Draws the current frame (at most ~60 fps). Returns false once the greeting is over.
bool renderStartupFrame() {
  if (startupTheme == STARTUP_OFF) return false;
  const uint32_t elapsed = millis() - startupStartedMs;
  if (elapsed > STARTUP_MS[startupTheme] || !klLights) {
    startupTheme = STARTUP_OFF;
    pixels.clear();
    showPixels();
    startupNeedsRedraw = true;
    return false;
  }
  static uint32_t lastFrameMs = 0;
  if (millis() - lastFrameMs < 16) return true;  // show() back-to-back starves the loop.
  lastFrameMs = millis();
  StartupRgbw frame[STARTUP_LEDS];
  renderStartupLights(startupTheme, elapsed, frame);
  pixels.setBrightness(ledBrightness);
  for (uint8_t led = 0; led < LED_COUNT; led++)
    pixels.setPixelColor(led, pixels.Color(frame[led].r, frame[led].g, frame[led].b, frame[led].w));
  showPixels();
  return true;
}

void startupTask(void *) {
  while (renderStartupFrame()) vTaskDelay(pdMS_TO_TICKS(5));
  startupInTask = false;
  vTaskDelete(nullptr);
}

// Boot: start the greeting and let a task animate it while setup() carries on.
void startStartupInBackground(uint8_t theme) {
  startStartup(theme);
  if (startupTheme == STARTUP_OFF) return;
  startupInTask = true;
  if (xTaskCreate(startupTask, "greeting", 3072, nullptr, 1, nullptr) != pdPASS) startupInTask = false;
}

// loop(): true while the greeting owns the LEDs.
bool drawStartup() {
  if (startupInTask) return true;
  if (renderStartupFrame()) return true;
  if (startupNeedsRedraw) {
    startupNeedsRedraw = false;
    if (baselineValid) updateDetectionDisplay(true);
    else showUncalibrated();
  }
  return false;
}

void triggerSocketSound(uint8_t slot, uint8_t physical) {
  if (soundEnabled) playSound(slot, SOCKET_SEMITONES[physical]);
}

uint8_t soundSlotFromName(const String &name) {
  for (uint8_t slot = 0; slot < SOUND_SLOT_COUNT; slot++)
    if (name == SOUND_SLOT_NAMES[slot]) return slot;
  return SOUND_SLOT_COUNT;
}

void installClip(uint8_t slot, int16_t *data, size_t samples) {
  xSemaphoreTake(clipMutex, portMAX_DELAY);  // Waits out a clip mid-playback.
  int16_t *old = clips[slot].data;
  clips[slot].data = data;
  clips[slot].samples = samples;
  xSemaphoreGive(clipMutex);
  free(old);
}

// Place/remove survive reboots and OTA as raw PCM files; preview is scratch.
bool clipPersists(uint8_t slot) { return slot == SOUND_PLACE || slot == SOUND_REMOVE; }

String clipPath(uint8_t slot) { return String("/") + SOUND_SLOT_NAMES[slot] + ".pcm"; }

void saveClip(uint8_t slot, const int16_t *data, size_t samples) {
  if (!clipStorageReady || !clipPersists(slot)) return;
  const String path = clipPath(slot);
  if (!data) {
    if (LittleFS.exists(path)) LittleFS.remove(path);
    return;
  }
  const size_t bytes = samples * sizeof(int16_t);
  File file = LittleFS.open(path, "w");
  const bool ok = file && file.write((const uint8_t *)data, bytes) == bytes;
  file.close();
  if (!ok) {
    LittleFS.remove(path);
    Out.printf("clip save FAILED: %s\n", SOUND_SLOT_NAMES[slot]);
  }
}

void loadSavedClips() {
  for (uint8_t slot = 0; slot < SOUND_SLOT_COUNT; slot++) {
    const String path = clipPath(slot);
    if (!clipPersists(slot) || !LittleFS.exists(path)) continue;
    File file = LittleFS.open(path, "r");
    const size_t bytes = file.size();
    int16_t *data = nullptr;
    if (bytes && bytes % 2 == 0 && bytes <= MAX_CLIP_SAMPLES * 2 &&
        (data = (int16_t *)malloc(bytes)) && file.read((uint8_t *)data, bytes) == bytes) {
      installClip(slot, data, bytes / 2);
    } else {
      free(data);
      Out.printf("saved %s clip unreadable; using tack\n", SOUND_SLOT_NAMES[slot]);
    }
    file.close();
  }
}

void saveSoundSettings() {
  Preferences prefs;
  prefs.begin("sound", false);
  prefs.putUChar("volume", placeVolume);
  prefs.putUChar("placeVol", placeVolume);
  prefs.putUChar("removeVol", removeVolume);
  prefs.putUChar("celebVol", celebrationVolume);
  prefs.putUChar("startVol", startupVolume);
  prefs.putUChar("placeSound", selectedPlaceSound);
  prefs.putUChar("removeSound", selectedRemoveSound);
  prefs.putBool("enabled", soundEnabled);
  prefs.putUChar("celebration", selectedCelebration);
  prefs.putUChar("startup", selectedStartup);
  prefs.end();
}

void loadSoundSettings() {
  Preferences prefs;
  prefs.begin("sound", true);
  soundVolume = prefs.getUChar("volume", DEFAULT_SOUND_VOLUME);
  placeVolume = prefs.getUChar("placeVol", soundVolume);
  removeVolume = prefs.getUChar("removeVol", placeVolume);
  celebrationVolume = prefs.getUChar("celebVol", soundVolume);
  startupVolume = prefs.getUChar("startVol", DEFAULT_STARTUP_VOLUME);
  soundVolume = placeVolume;
  selectedPlaceSound = prefs.getUChar("placeSound", DEFAULT_PLACE_SOUND);
  if (selectedPlaceSound > PLACE_SOUND_COUNT) selectedPlaceSound = DEFAULT_PLACE_SOUND;
  selectedRemoveSound = prefs.getUChar("removeSound", DEFAULT_REMOVE_SOUND);
  if (selectedRemoveSound > REMOVE_SOUND_COUNT) selectedRemoveSound = DEFAULT_REMOVE_SOUND;
  soundEnabled = prefs.getBool("enabled", true);
  selectedCelebration = prefs.getUChar("celebration", DEFAULT_CELEBRATION);
  if (selectedCelebration > CELEBRATION_MAX) selectedCelebration = 0;
  selectedStartup = prefs.getUChar("startup", DEFAULT_STARTUP);
  if (selectedStartup > STARTUP_COUNT) selectedStartup = DEFAULT_STARTUP;
  prefs.end();
  prefs.begin("wave", true);
  WaveSettings saved;
  if (prefs.getBytesLength("v1") == sizeof(saved) &&
      prefs.getBytes("v1", &saved, sizeof(saved)) == sizeof(saved) && validWaveSettings(saved))
    waveSettings = saved;
  prefs.end();
  prefs.begin("pulse", true);
  PulseSettings savedPulseBlob;
  if (prefs.getBytesLength("v1") == sizeof(savedPulseBlob) &&
      prefs.getBytes("v1", &savedPulseBlob, sizeof(savedPulseBlob)) == sizeof(savedPulseBlob) &&
      validPulseSettings(savedPulseBlob))
    savedPulse = savedPulseBlob;
  pulse = savedPulse;
  prefs.end();
}

uint32_t clipMs(uint8_t slot) {
  if (slot == SOUND_TACK) return TACK_PCM_LEN / 2 * 1000 / AUDIO_SAMPLE_RATE;
  return clips[slot].samples * 1000 / CLIP_SAMPLE_RATE;
}

void queueSynth(uint8_t slot) {
  if ((!soundEnabled && !manualCelebration) || celebrationVolume == 0 || !audioReady || !soundQueue) return;
  SoundRequest request = {};
  request.slot = slot;
  request.volumeCategory = VOL_CELEBRATION;
  request.generation = ++soundGeneration;
  request.wave = activeWave;
  request.startedMs = celebrationStartedMs;
  xQueueSend(soundQueue, &request, 0);
}

void stopCelebration(const char *why) {
  wavePreviewPaused = false;
  if (!celebrationStartedMs) return;
  celebrationStartedMs = 0;
  manualCelebration = false;
  soundGeneration++;  // stops a synthesized celebration sound
  Out.printf("celebration %u: stop (%s)\n", celebrationKind, why);
}

uint8_t pickCelebration() {
  if (selectedCelebration >= 1 && selectedCelebration <= CELEBRATION_MAX &&
      selectedCelebration != CELEBRATION_NONE)
    return selectedCelebration;
  uint8_t kind;
  do kind = random(1, CELEBRATION_MAX + 1);
  while (kind == CELEBRATION_NONE || kind == celebrationKind);
  return kind;
}

void startCelebration(uint8_t kind, bool manual = false, const WaveSettings *preview = nullptr) {
  stopCelebration("replaced");
  manualCelebration = manual;
  if (manual) rainbowMode = true;
  if (lastSocketPlacedPhysical < 0) lastSocketPlacedPhysical = LED_COUNT / 2;
  activeWave = preview ? *preview : waveSettings;
  waveFadeStartLogged = waveFadeEndLogged = false;
  celebrationKind = kind;
  celebrationStartedMs = millis() | 1;
  celebrationSoundQueued = false;
  for (uint8_t r = 0; r < FIREWORK_COUNT; r++) {
    fireworkBurst[r] = random(LED_COUNT);
    fireworkHue[r] = random(65536);
  }
  Out.printf("celebration %u\n", kind);
  if (kind == 1) Out.printf("wave: start=%lu blend=%lu fade-start=%lu fade-end=%lu fade-duration=%lu ms\n",
      activeWave.waveStartMs, activeWave.waveStartMs + activeWave.blendMs,
      activeWave.fadeStartMs, waveFadeEnd(activeWave), activeWave.fadeMs);
}

// Length after the arrival flash; celebration 1 is the wave/rainbow chain below.
uint32_t celebrationShowMs(uint8_t kind) {
  switch (kind) {
    case 2: return TWINKLE_MS;
    case 3: return FIREWORKS_MS;
    case 4: return FANFARE_MS;
    case 5: return GLISSANDO_MS;
    case 7: return GTA_MISSION_PCM_MS;
    case 8: return JAK_POWERCELL_PCM_MS;
    case 9: return LIGHTSABER_PCM_MS + 1400;
  }
  return 0;
}

uint8_t celebrationSound(uint8_t kind) {
  switch (kind) {
    case 2: return SOUND_TWINKLE;
    case 3: return SOUND_FIREWORKS;
    case 4: return SOUND_FANFARE;
    case 7: return SOUND_MISSION;
    case 8: return SOUND_POWERCELL;
    case 9: return SOUND_SABER;
  }
  return SOUND_GLISSANDO;
}

// Each bell's socket sparkles warm white with a gold halo on its neighbours; the
// chord lifts the whole rack to a soft gold glow that fades out.
void drawTwinkle(uint32_t elapsed) {
  float rgbw[LED_COUNT][4] = {};
  for (uint8_t i = 0; i < TWINKLE_NOTE_COUNT; i++) {
    if (elapsed < TWINKLE_NOTE_MS[i]) continue;
    const float age = (elapsed - TWINKLE_NOTE_MS[i]) / 1000.0f;
    const float level = expf(-age * 3.5f);
    const int led = TWINKLE_NOTE_LED[i];
    rgbw[led][3] += 230 * level;
    rgbw[led][0] += 255 * level; rgbw[led][1] += 150 * level; rgbw[led][2] += 40 * level;
    for (int side : { led - 1, led + 1 }) {
      if (side < 0 || side >= LED_COUNT) continue;
      rgbw[side][0] += 90 * level; rgbw[side][1] += 45 * level;
    }
  }
  if (elapsed >= TWINKLE_CHORD_MS) {
    const float age = (elapsed - TWINKLE_CHORD_MS) / 1000.0f;
    const float glow = min(1.0f, age * 8) * expf(-age * 1.7f);
    for (uint8_t led = 0; led < LED_COUNT; led++) {
      const float shimmer = 0.75f + 0.25f * sinf(age * 9 + led * 1.7f);
      rgbw[led][0] += 200 * glow * shimmer; rgbw[led][1] += 110 * glow * shimmer;
      rgbw[led][2] += 20 * glow * shimmer;
    }
    for (uint8_t led : TWINKLE_CHORD_LEDS) rgbw[led][3] += 200 * glow;
  }
  for (uint8_t led = 0; led < LED_COUNT; led++)
    pixels.setPixelColor(led, pixels.Color(min(255.0f, rgbw[led][0]), min(255.0f, rgbw[led][1]),
                                           min(255.0f, rgbw[led][2]), min(255.0f, rgbw[led][3])));
}

// pixels.ColorHSV + gamma, split into r/g/b.
void hueRgb(uint16_t hue, uint8_t &r, uint8_t &g, uint8_t &b) {
  const uint32_t c = pixels.gamma32(pixels.ColorHSV(hue));
  r = c >> 16; g = c >> 8; b = c;
}

// Rockets fly from the placed socket to a random spot, flash the rack and burst there.
void drawFireworks(uint32_t elapsed) {
  float rgbw[LED_COUNT][4] = {};
  const int origin = lastSocketPlacedPhysical >= 0 ? lastSocketPlacedPhysical : LED_COUNT / 2;
  for (uint8_t r = 0; r < FIREWORK_COUNT; r++) {
    const int32_t age = (int32_t)elapsed - FIREWORK_LAUNCH_MS[r];
    if (age < 0) continue;
    if (age < FIREWORK_WHISTLE_MS) {
      float p = (float)age / FIREWORK_WHISTLE_MS;
      p = p * (2 - p);
      const float head = origin + (fireworkBurst[r] - origin) * p;
      for (uint8_t led = 0; led < LED_COUNT; led++) {
        const float d = fabsf(led - head);
        if (d >= 1) continue;
        rgbw[led][0] += 120 * (1 - d);
        rgbw[led][1] += 50 * (1 - d);
        rgbw[led][3] += 200 * (1 - d);
      }
      continue;
    }
    const float t = (age - FIREWORK_WHISTLE_MS) / 1000.0f;
    if (t < 0.08f)
      for (uint8_t led = 0; led < LED_COUNT; led++) rgbw[led][3] += 255;
    const float radius = min(4.5f, t * 12), fade = expf(-t * 1.8f);
    uint8_t cr, cg, cb;
    hueRgb(fireworkHue[r], cr, cg, cb);
    for (uint8_t led = 0; led < LED_COUNT; led++) {
      const float d = fabsf(led - fireworkBurst[r]);
      if (d > radius + 0.5f) continue;
      float level = fade * (1 - d / (radius + 1.5f));
      if (random(100) < 25 * t) level *= 0.2f;  // twinkle out
      rgbw[led][0] += cr * level; rgbw[led][1] += cg * level; rgbw[led][2] += cb * level;
      if (t < 1.2f && random(100) < 8) rgbw[led][3] += 255 * fade;
    }
  }
  for (uint8_t led = 0; led < LED_COUNT; led++)
    pixels.setPixelColor(led, pixels.Color(min(255.0f, rgbw[led][0]), min(255.0f, rgbw[led][1]),
                                           min(255.0f, rgbw[led][2]), min(255.0f, rgbw[led][3])));
}

// Gold blocks climb with the notes, the long note strobes white over gold, then gold glitter fades.
void drawFanfare(uint32_t elapsed) {
  static const uint16_t NOTE_STARTS[] = { 0, 120, 240, 360, 690 };
  for (uint8_t led = 0; led < LED_COUNT; led++) {
    uint8_t r = 0, g = 0, w = 0;
    if (elapsed < FANFARE_HOLD_START_MS) {
      uint8_t note = 0;
      while (note + 1 < sizeof(NOTE_STARTS) / sizeof(NOTE_STARTS[0]) && elapsed >= NOTE_STARTS[note + 1]) note++;
      const uint8_t lit = (note + 1) * LED_COUNT / 6;
      if (led < lit) { r = 255; g = 140; }
      if (led < lit && led + 2 >= lit) w = 255;
    } else if (elapsed < FANFARE_HOLD_END_MS) {
      r = 255; g = 140;
      if (((elapsed - FANFARE_HOLD_START_MS) / 40) % 2 == 0) w = 255;
    } else {
      const float f = 1 - (float)(elapsed - FANFARE_HOLD_END_MS) / (FANFARE_MS - FANFARE_HOLD_END_MS);
      if (random(100) < 35) { r = 255 * f; g = 140 * f; w = random(100) < 20 ? 200 * f : 0; }
    }
    pixels.setPixelColor(led, pixels.Color(r, g, 0, w));
  }
}

// Each key lights in its rainbow colour as its note sounds; the chord flashes white into a
// fading rainbow.
void drawGlissando(uint32_t elapsed) {
  for (uint8_t led = 0; led < LED_COUNT; led++) {
    float level = 0;
    const uint32_t starts[2] = { (uint32_t)led * GLISSANDO_STEP_MS,
                                 GLISSANDO_DOWN_MS + (uint32_t)(LED_COUNT - 1 - led) * GLISSANDO_STEP_MS };
    for (uint32_t start : starts)
      if (elapsed >= start) level = max(level, expf(-(elapsed - start) / 250.0f));
    uint8_t white = 0;
    if (elapsed >= GLISSANDO_CHORD_MS) {
      const float t = (elapsed - GLISSANDO_CHORD_MS) / 1000.0f;
      level = max(level, expf(-t * 1.2f));
      if (t < 0.1f) white = 255;
    }
    uint8_t r, g, b;
    hueRgb((uint32_t)led * 65536 / LED_COUNT + elapsed * 20, r, g, b);
    pixels.setPixelColor(led, pixels.Color(r * level, g * level, b * level, white));
  }
}

// Mission Passed: warm amber/gold + green wave glow.
void drawMissionPassed(uint32_t elapsed) {
  const float dur = (float)GTA_MISSION_PCM_MS;
  const float fadeIn = min(1.0f, elapsed / 300.0f);
  const float fadeOut = elapsed > dur - 900.0f ? max(0.0f, (dur - elapsed) / 900.0f) : 1.0f;
  const float env = fadeIn * fadeOut;
  for (uint8_t led = 0; led < LED_COUNT; led++) {
    const float wave = 0.5f + 0.5f * sinf(elapsed * 0.0055f - led * 0.55f);
    const float greenAccent = 0.5f + 0.5f * sinf(elapsed * 0.0032f + led * 0.7f);
    const uint8_t r = (uint8_t)(240.0f * wave * env);
    const uint8_t g = (uint8_t)((130.0f * wave + 95.0f * greenAccent) * env);
    const uint8_t w = (uint8_t)(70.0f * wave * wave * env);
    pixels.setPixelColor(led, pixels.Color(r, g, 0, w));
  }
}

// Power Cell: spinning golden-amber & cyan energy pulse.
void drawPowerCell(uint32_t elapsed) {
  const float dur = (float)JAK_POWERCELL_PCM_MS;
  const float fadeOut = elapsed > dur - 700.0f ? max(0.0f, (dur - elapsed) / 700.0f) : 1.0f;
  const float center = 5.5f + 4.5f * sinf(elapsed * 0.007f);
  for (uint8_t led = 0; led < LED_COUNT; led++) {
    const float d = fabsf(led - center);
    const float orb = expf(-d * d * 0.35f);
    const float eco = 0.35f + 0.65f * (0.5f + 0.5f * sinf(elapsed * 0.009f + led * 0.8f));
    const uint8_t r = (uint8_t)(min(255.0f, (255.0f * orb + 50.0f * eco) * fadeOut));
    const uint8_t g = (uint8_t)(min(255.0f, (175.0f * orb + 150.0f * eco) * fadeOut));
    const uint8_t b = (uint8_t)(min(255.0f, (40.0f * orb + 190.0f * eco) * fadeOut));
    const uint8_t w = (uint8_t)(min(255.0f, 190.0f * orb * fadeOut));
    pixels.setPixelColor(led, pixels.Color(r, g, b, w));
  }
}

// Lightsaber blade: ignites left->right, holds bright with subtle hum, then fades out smoothly.
void drawLightsaber(uint32_t elapsed) {
  const float totalMs = (float)(LIGHTSABER_PCM_MS + 1400);
  const float igniteMs = 260.0f;
  const float fadeStartMs = (float)LIGHTSABER_PCM_MS;
  const float bladeLen = elapsed < igniteMs ? (float)LED_COUNT * (elapsed / igniteMs) : (float)LED_COUNT;
  float fade = 1.0f;
  if (elapsed > fadeStartMs) {
    const float t = constrain((elapsed - fadeStartMs) / (totalMs - fadeStartMs), 0.0f, 1.0f);
    fade = powf(1.0f - t, 1.8f);
  }
  const float hum = (0.88f + 0.12f * sinf(elapsed * 0.055f)) * fade;
  for (uint8_t led = 0; led < LED_COUNT; led++) {
    const float cov = constrain(bladeLen - led, 0.0f, 1.0f);
    if (cov <= 0.0f) { pixels.setPixelColor(led, 0); continue; }
    const uint8_t r = (uint8_t)(20.0f * hum * cov);
    const uint8_t g = (uint8_t)(180.0f * hum * cov);
    const uint8_t b = (uint8_t)(255.0f * fade * cov);
    const uint8_t w = (uint8_t)(100.0f * hum * cov);
    pixels.setPixelColor(led, pixels.Color(r, g, b, w));
  }
}

void drawCelebration(uint8_t kind, uint32_t elapsed) {
  pixels.setBrightness(ledBrightness);
  if (kind == 2) drawTwinkle(elapsed);
  else if (kind == 3) drawFireworks(elapsed);
  else if (kind == 4) drawFanfare(elapsed);
  else if (kind == 7) drawMissionPassed(elapsed);
  else if (kind == 8) drawPowerCell(elapsed);
  else if (kind == 9) drawLightsaber(elapsed);
  else drawGlissando(elapsed);
  showPixels();
}

void updateSocketSoundEvents(const uint8_t presenceStrength[SENSOR_COUNT]) {
  for (uint8_t physical = 0; physical < SENSOR_COUNT; physical++) {
    SocketAudioState next = socketAudioState[physical];
    if (presenceStrength[physical] <= SOUND_MISSING_THRESHOLD)
      next = SOCKET_AUDIO_MISSING;
    else if (presenceStrength[physical] >= SOUND_PRESENT_THRESHOLD)
      next = SOCKET_AUDIO_PRESENT;
    // The hysteresis band only holds a known state. From UNKNOWN (boot,
    // "sound on") a socket inside the band would otherwise stay undecided
    // forever: no missing pulse, and the rack never counts as full.
    else if (next == SOCKET_AUDIO_UNKNOWN)
      next = presenceStrength[physical] >= 128 ? SOCKET_AUDIO_PRESENT : SOCKET_AUDIO_MISSING;

    if (next == socketAudioState[physical]) continue;
    const SocketAudioState previous = socketAudioState[physical];
    if (previous != SOCKET_AUDIO_UNKNOWN)
      triggerSocketSound(next == SOCKET_AUDIO_PRESENT ? SOUND_PLACE : SOUND_REMOVE,
                         physical);
    if (previous == SOCKET_AUDIO_MISSING && next == SOCKET_AUDIO_PRESENT) {
      socketArrivalStartedMs[physical] = millis();
      lastSocketPlacedPhysical = physical;
    } else if (next == SOCKET_AUDIO_MISSING) {
      socketArrivalStartedMs[physical] = 0;
      socketMissingSinceMs[physical] = millis();
    }
    socketAudioState[physical] = next;
  }
}

bool drawSocketArrivals(uint32_t now) {
  bool active = false;
  for (uint8_t physical = 0; physical < SENSOR_COUNT; physical++) {
    const uint32_t started = socketArrivalStartedMs[physical];
    if (!started) continue;
    const uint32_t elapsed = now - started;
    if (elapsed >= SOCKET_ARRIVAL_MS) {
      socketArrivalStartedMs[physical] = 0;
      continue;
    }

    active = true;
    // A confident arrival acknowledgement: bright, a quick blink, then a
    // longer bright hold. This overlays the missing-socket display.
    if (elapsed < SOCKET_ARRIVAL_ON_MS ||
        elapsed >= SOCKET_ARRIVAL_ON_MS + SOCKET_ARRIVAL_BLINK_MS)
      pixels.setPixelColor(physical, pixels.Color(70, 45, 0, 220));
    else
      pixels.setPixelColor(physical, 0);
  }
  return active;
}

void drawCompletionWave(uint32_t now, uint32_t waveElapsed, uint8_t opacity) {
  if (lastSocketPlacedPhysical < 0) return;
  if (!wavePreviewPaused && now - lastRainbowMs >= 25) {
    lastRainbowMs = now;
    rainbowPhase += 256;
  }

  pixels.setBrightness(ledBrightness);
  pixels.clear();
  const uint8_t origin = lastSocketPlacedPhysical;
  const uint8_t maxDistance = max(origin, (uint8_t)(LED_COUNT - 1 - origin));
  // A two-LED-wide feathered front works like a scarf joint: while one LED is
  // nearly filled, the next has already begun glowing. The gradient slides
  // continuously outward instead of stepping from pixel to pixel.
  const float progress = (float)waveElapsed / activeWave.waveMs;
  const float easedProgress = progress * progress * (3.0f - 2.0f * progress);
  const uint32_t travel256 = maxDistance * 256 +
      activeWave.feather256 - 256;
  // Begin with only the placed socket illuminated. Smoothstep acceleration
  // gradually grows the two-LED scarf front instead of snapping the neighbor
  // on as soon as the completion wave starts.
  const uint32_t radius256 = 256 + easedProgress * travel256;
  uint8_t rainbowBlend = 0;
  if (waveElapsed > activeWave.blendMs) {
    rainbowBlend = min((uint32_t)255,
        (waveElapsed - activeWave.blendMs) * 255 /
        (activeWave.waveMs - activeWave.blendMs));
  }

  for (uint8_t led = 0; led < LED_COUNT; led++) {
    const uint16_t distance256 = abs((int)led - (int)origin) * 256;
    const uint8_t reveal = waveReveal(radius256, distance256, activeWave.feather256);
    if (!reveal) continue;

    const uint16_t hue = rainbowPhase + (uint32_t)led * 65536 / LED_COUNT;
    const uint32_t rainbow = pixels.gamma32(pixels.ColorHSV(hue));
    const uint8_t rainbowRed = (rainbow >> 16) & 0xFF;
    const uint8_t rainbowGreen = (rainbow >> 8) & 0xFF;
    const uint8_t rainbowBlue = rainbow & 0xFF;
    const uint8_t red = ((uint16_t)70 * (255 - rainbowBlend) +
                         (uint16_t)rainbowRed * rainbowBlend) / 255;
    const uint8_t green = ((uint16_t)45 * (255 - rainbowBlend) +
                           (uint16_t)rainbowGreen * rainbowBlend) / 255;
    const uint8_t blue = (uint16_t)rainbowBlue * rainbowBlend / 255;
    const uint8_t white = (uint16_t)220 * (255 - rainbowBlend) / 255;
    pixels.setPixelColor(led, pixels.Color(
        (uint32_t)red * reveal * opacity / (255 * 255),
        (uint32_t)green * reveal * opacity / (255 * 255),
        (uint32_t)blue * reveal * opacity / (255 * 255),
        (uint32_t)white * reveal * opacity / (255 * 255)));
  }
  showPixels();
}

bool tcaSelect(uint8_t channel) {
  Wire.beginTransmission(TCA_ADDR);
  Wire.write(1u << channel);
  return Wire.endTransmission() == 0;
}

bool tcaDisableAll() {
  Wire.beginTransmission(TCA_ADDR);
  Wire.write(0);
  return Wire.endTransmission() == 0;
}

bool ldcWrite16(uint8_t reg, uint16_t value) {
  Wire.beginTransmission(LDC_ADDR);
  Wire.write(reg);
  Wire.write(value >> 8);
  Wire.write(value & 0xFF);
  return Wire.endTransmission() == 0;
}

bool ldcRead16(uint8_t reg, uint16_t &value) {
  Wire.beginTransmission(LDC_ADDR);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom(LDC_ADDR, (uint8_t)2) != 2) return false;
  value = ((uint16_t)Wire.read() << 8) | Wire.read();
  return true;
}

bool ldcReadChannel(uint8_t channel, uint32_t &value, uint8_t &errors) {
  uint16_t msb, lsb;
  const uint8_t reg = channel * 2;
  if (!ldcRead16(reg, msb) || !ldcRead16(reg + 1, lsb)) return false;
  errors = msb >> 12;
  value = ((uint32_t)(msb & 0x0FFF) << 16) | lsb;
  return true;
}

bool probeLdc(uint8_t muxChannel, bool verbose = true) {
  if (!tcaSelect(muxChannel)) {
    if (verbose) Out.printf("mux%d: TCA select FAILED\n", muxChannel);
    return false;
  }
  uint16_t manufacturer = 0, device = 0;
  const bool ok = ldcRead16(0x7E, manufacturer) && ldcRead16(0x7F, device);
  if (verbose) {
    Out.printf("mux%d: LDC addr=0x%02X manufacturer=0x%04X device=0x%04X %s\n",
                  muxChannel, LDC_ADDR, manufacturer, device,
                  ok && manufacturer == 0x5449 && device == 0x3055 ? "OK" : "FAILED");
  }
  return ok && manufacturer == 0x5449 && device == 0x3055;
}

bool configureLdc(uint8_t muxChannel) {
  if (!tcaSelect(muxChannel) || !ldcWrite16(0x1C, 0x8000)) return false;
  delay(5);

  for (uint8_t channel = 0; channel < CHANNELS_PER_LDC; channel++) {
    if (!ldcWrite16(0x08 + channel, RCOUNT)) return false;
    if (!ldcWrite16(0x10 + channel, settleCount)) return false;
    if (!ldcWrite16(0x14 + channel, CLOCK_DIVIDERS)) return false;
    if (!ldcWrite16(0x1E + channel, (uint16_t)driveCode << 11)) return false;
  }

  // Put conversion errors in DATAx_MSB. Four-channel autoscan; 10 MHz
  // deglitch is the lowest option above the board's ~3.1-4.6 MHz tanks.
  if (!ldcWrite16(0x19, 0xF8FC)) return false;
  if (!ldcWrite16(0x1B, 0xC20D)) return false;
  // Internal reference (CLKIN is grounded), RP override, auto amplitude off.
  // CONFIG must be written last; clearing SLEEP_MODE_EN starts conversion.
  if (!ldcWrite16(0x1A, 0x1481)) return false;
  return true;
}

bool configureAll() {
  bool allOk = true;
  for (uint8_t chip = 0; chip < LDC_COUNT; chip++) {
    const bool ok = probeLdc(chip, false) && configureLdc(chip);
    Out.printf("configure mux%d/LDC%d: %s\n", chip, chip + 1, ok ? "OK" : "FAILED");
    allOk &= ok;
  }
  tcaDisableAll();
  delay(100);
  sensorsInitialized = allOk;
  return allOk;
}

bool ensureSensorsInitialized() {
  if (sensorsInitialized) return true;
  Out.println("sensors were not initialized; initializing now...");
  baselineValid = false;
  emptyCapture.valid = false;
  if (configureAll()) {
    Out.println("sensor init=OK");
    return true;
  }
  Out.println("sensor init=FAILED; measurement cancelled");
  return false;
}

// DATAx_MSB error bits (>> 12): UR 8, OR 4, WD 2, AE 1. AE (amplitude low)
// is on for every channel of these boards and the data is still good.
constexpr uint8_t LDC_CONVERSION_FAULT = 0x0E;
constexpr uint32_t LDC_FULL_SCALE = 0x0FFFFF00;
uint32_t lastGoodValue[SENSOR_COUNT] = {};
uint32_t sensorGlitches[SENSOR_COUNT] = {};
uint32_t lastGlitchRaw[SENSOR_COUNT] = {};
uint8_t lastGlitchErrors[SENSOR_COUNT] = {};

bool readAll(uint32_t values[SENSOR_COUNT], uint8_t errors[SENSOR_COUNT]) {
  bool allOk = true;
  for (uint8_t chip = 0; chip < LDC_COUNT; chip++) {
    if (!tcaSelect(chip)) {
      allOk = false;
      continue;
    }
    for (uint8_t channel = 0; channel < CHANNELS_PER_LDC; channel++) {
      const uint8_t sensor = chip * CHANNELS_PER_LDC + channel;
      if (!ldcReadChannel(channel, values[sensor], errors[sensor])) {
        values[sensor] = 0;
        errors[sensor] = 0xFF;
        allOk = false;
      } else if ((errors[sensor] & LDC_CONVERSION_FAULT) || values[sensor] >= LDC_FULL_SCALE) {
        // A conversion where the tank stalled (watchdog, over/under-range)
        // reads near full scale and looks like a socket arriving: hold the
        // channel's last good value instead.
        sensorGlitches[sensor]++;
        lastGlitchRaw[sensor] = values[sensor];
        lastGlitchErrors[sensor] = errors[sensor];
        if (lastGoodValue[sensor]) values[sensor] = lastGoodValue[sensor];
        else {
          errors[sensor] = 0xFF;
          allOk = false;
        }
      } else {
        lastGoodValue[sensor] = values[sensor];
      }
    }
  }
  tcaDisableAll();
  return allOk;
}

uint32_t detectionThreshold(uint8_t sensor) {
  const uint64_t noiseThreshold =
      (uint64_t)baselineNoise[sensor] * DETECTION_NOISE_MULTIPLIER;
  return max(DETECTION_FLOOR,
             (uint32_t)min(noiseThreshold, (uint64_t)UINT32_MAX));
}

void setAllPixels(uint32_t color) {
  for (uint8_t led = 0; led < LED_COUNT; led++) pixels.setPixelColor(led, color);
  showPixels();
}

void showUncalibrated() {
  if (otaInProgress) return;
  pixels.setBrightness(ledBrightness);
  if (rainbowMode) return;
  if (!detectionDisplayEnabled) {
    pixels.clear();
    showPixels();
    return;
  }
  setAllPixels(pixels.Color(0, 0, 10, 2));  // Dim blue: waiting for calibration.
}

void showCalibrationProgress(uint8_t completed, uint8_t total) {
  pixels.clear();
  const uint8_t lit = ((uint16_t)completed * LED_COUNT + total - 1) / total;
  for (uint8_t led = 0; led < LED_COUNT; led++)
    pixels.setPixelColor(led, led < lit ? pixels.Color(0, 0, 20, 8)
                                       : pixels.Color(0, 0, 3, 0));
  showPixels();
}

bool wizardActive() {
  return wizardPhase != WIZARD_IDLE;
}

bool captureVector(VectorCapture &capture, const char *name) {
  if (!ensureSensorsInitialized()) return false;
  constexpr uint8_t SAMPLE_COUNT = 64;
  uint64_t sums[SENSOR_COUNT] = {};
  uint32_t minima[SENSOR_COUNT];
  uint32_t maxima[SENSOR_COUNT] = {};
  for (uint8_t sensor = 0; sensor < SENSOR_COUNT; sensor++) minima[sensor] = UINT32_MAX;

  uint32_t values[SENSOR_COUNT] = {};
  uint8_t errors[SENSOR_COUNT] = {};
  uint8_t good = 0;
  capture.valid = false;
  Out.printf("capturing %s: hold everything still...\n", name);
  for (uint8_t sample = 0; sample < SAMPLE_COUNT; sample++) {
    if (readAll(values, errors)) {
      for (uint8_t sensor = 0; sensor < SENSOR_COUNT; sensor++) {
        sums[sensor] += values[sensor];
        minima[sensor] = min(minima[sensor], values[sensor]);
        maxima[sensor] = max(maxima[sensor], values[sensor]);
      }
      good++;
    }
    showCalibrationProgress(sample + 1, SAMPLE_COUNT);
#ifdef WORKSHOP_BUILD
    ArduinoOTA.handle();
#endif
    delay(5);
  }
  if (good < SAMPLE_COUNT * 9 / 10) {
    Out.printf("capture FAILED: only %u/%u complete samples\n", good, SAMPLE_COUNT);
    return false;
  }
  for (uint8_t sensor = 0; sensor < SENSOR_COUNT; sensor++) {
    capture.mean[sensor] = sums[sensor] / good;
    capture.range[sensor] = maxima[sensor] - minima[sensor];
  }
  capture.valid = true;
  Out.printf("captured %s (%u samples)\n", name, good);
  return true;
}

void showWizardPrompt() {
  pixels.setBrightness(ledBrightness);
  pixels.clear();
  if (wizardPhase == WIZARD_WAIT_EMPTY) {
    setAllPixels(pixels.Color(0, 0, 22, 3));
  } else if (wizardPhase == WIZARD_WAIT_FULL) {
    setAllPixels(pixels.Color(0, 25, 0, 3));
  } else if (wizardPhase == WIZARD_WAIT_MISSING) {
    for (uint8_t physical = 0; physical < LED_COUNT; physical++)
      pixels.setPixelColor(physical,
          physical == wizardMissingPhysical ? pixels.Color(35, 0, 35, 12)
                                             : pixels.Color(0, 16, 0, 1));
    showPixels();
  }
}

void printUint32Vector(const char *name, const uint32_t values[SENSOR_COUNT]) {
  Out.printf("static const uint32_t %s[12] = {\n  ", name);
  for (uint8_t sensor = 0; sensor < SENSOR_COUNT; sensor++) {
    Out.printf("%lu%s", (unsigned long)values[sensor],
               sensor + 1 == SENSOR_COUNT ? "" : ", ");
  }
  Out.println("\n};");
}

void printWizardDefaults() {
  if (!wizardEmpty.valid || !wizardFull.valid) {
    Out.println("wizard data incomplete");
    return;
  }
  for (uint8_t physical = 0; physical < SENSOR_COUNT; physical++) {
    if (!wizardMissing[physical].valid) {
      Out.printf("wizard data incomplete: missing %s mm capture\n", PHYSICAL_LABELS[physical]);
      return;
    }
  }

  Out.println();
  Out.println("===== COPY-PASTE CALIBRATION DEFAULTS =====");
  Out.println("// Sensor order: 5, 5.5, 4, 4.5, 8, 9, 6, 7, 12, 13, 10, 11 mm");
  Out.println("// Missing rows: 4, 4.5, 5, 5.5, 6, 7, 8, 9, 10, 11, 12, 13 mm");
  printUint32Vector("DEFAULT_EMPTY", wizardEmpty.mean);
  printUint32Vector("DEFAULT_EMPTY_RANGE", wizardEmpty.range);
  printUint32Vector("DEFAULT_FULL", wizardFull.mean);
  printUint32Vector("DEFAULT_FULL_RANGE", wizardFull.range);

  Out.println("static const uint32_t DEFAULT_MISSING[12][12] = {");
  for (uint8_t physical = 0; physical < SENSOR_COUNT; physical++) {
    Out.printf("  { // %s mm missing\n    ", PHYSICAL_LABELS[physical]);
    for (uint8_t sensor = 0; sensor < SENSOR_COUNT; sensor++)
      Out.printf("%lu%s", (unsigned long)wizardMissing[physical].mean[sensor],
                 sensor + 1 == SENSOR_COUNT ? "" : ", ");
    Out.printf("\n  }%s\n", physical + 1 == SENSOR_COUNT ? "" : ",");
  }
  Out.println("};");

  Out.println("static const uint32_t DEFAULT_MISSING_RANGE[12][12] = {");
  for (uint8_t physical = 0; physical < SENSOR_COUNT; physical++) {
    Out.printf("  { // %s mm missing\n    ", PHYSICAL_LABELS[physical]);
    for (uint8_t sensor = 0; sensor < SENSOR_COUNT; sensor++)
      Out.printf("%lu%s", (unsigned long)wizardMissing[physical].range[sensor],
                 sensor + 1 == SENSOR_COUNT ? "" : ", ");
    Out.printf("\n  }%s\n", physical + 1 == SENSOR_COUNT ? "" : ",");
  }
  Out.println("};");

  Out.println("static const int32_t DEFAULT_REMOVAL_SIGNATURE[12][12] = {");
  for (uint8_t physical = 0; physical < SENSOR_COUNT; physical++) {
    Out.printf("  { // %s mm: full - missing\n    ", PHYSICAL_LABELS[physical]);
    for (uint8_t sensor = 0; sensor < SENSOR_COUNT; sensor++) {
      const int32_t signature = (int32_t)wizardFull.mean[sensor] -
                                (int32_t)wizardMissing[physical].mean[sensor];
      Out.printf("%ld%s", (long)signature, sensor + 1 == SENSOR_COUNT ? "" : ", ");
    }
    Out.printf("\n  }%s\n", physical + 1 == SENSOR_COUNT ? "" : ",");
  }
  Out.println("};");
  Out.println("===== END CALIBRATION DEFAULTS =====");
}

void printWizardPrompt() {
  if (wizardPhase == WIZARD_WAIT_EMPTY) {
    Out.println("WIZARD 1/14: REMOVE ALL sockets, keep hands away, then type: next");
  } else if (wizardPhase == WIZARD_WAIT_FULL) {
    Out.println("WIZARD 2/14: INSERT ALL sockets, keep hands away, then type: next");
  } else if (wizardPhase == WIZARD_WAIT_MISSING) {
    Out.printf("WIZARD %u/14: leave every socket present except REMOVE %s mm, then type: next\n",
               wizardMissingPhysical + 3, PHYSICAL_LABELS[wizardMissingPhysical]);
  }
  showWizardPrompt();
}

void loadDefaultCalibration() {
  wizardEmpty.valid = true;
  wizardFull.valid = true;
  for (uint8_t sensor = 0; sensor < SENSOR_COUNT; sensor++) {
    wizardEmpty.mean[sensor] = DEFAULT_EMPTY[sensor];
    wizardEmpty.range[sensor] = DEFAULT_EMPTY_RANGE[sensor];
    wizardFull.mean[sensor] = DEFAULT_FULL[sensor];
    wizardFull.range[sensor] = DEFAULT_FULL_RANGE[sensor];
    baseline[sensor] = DEFAULT_EMPTY[sensor];
    baselineNoise[sensor] = DEFAULT_EMPTY_RANGE[sensor];
  }
  for (uint8_t physical = 0; physical < SENSOR_COUNT; physical++) {
    wizardMissing[physical] = VectorCapture();
    const uint8_t sensor = PHYSICAL_TO_SENSOR[physical];
    wizardMissing[physical].mean[sensor] = DEFAULT_MISSING_DIRECT[physical];
    wizardMissing[physical].range[sensor] = DEFAULT_MISSING_DIRECT_RANGE[physical];
  }
  baselineValid = true;
  guidedCalibrationValid = true;
}

// The last completed wizard run, kept in NVS so it survives reboots and
// OTA updates. Bump the version when VectorCapture's layout changes.
constexpr uint32_t SAVED_CALIBRATION_VERSION = 1;
struct SavedCalibration {
  uint32_t version;
  VectorCapture empty;
  VectorCapture full;
  VectorCapture missing[SENSOR_COUNT];
};

void saveCalibration() {
  SavedCalibration saved;
  saved.version = SAVED_CALIBRATION_VERSION;
  saved.empty = wizardEmpty;
  saved.full = wizardFull;
  for (uint8_t physical = 0; physical < SENSOR_COUNT; physical++)
    saved.missing[physical] = wizardMissing[physical];
  Preferences prefs;
  prefs.begin("calibration", false);
  const size_t written = prefs.putBytes("wizard", &saved, sizeof(saved));
  prefs.end();
  calibrationSaved = written == sizeof(saved);
  Out.println(written == sizeof(saved) ? "calibration saved to flash"
                                       : "calibration save FAILED");
}

bool loadSavedCalibration() {
  SavedCalibration saved;
  Preferences prefs;
  prefs.begin("calibration", true);
  const size_t read = prefs.getBytes("wizard", &saved, sizeof(saved));
  prefs.end();
  if (read != sizeof(saved) || saved.version != SAVED_CALIBRATION_VERSION) return false;
  wizardEmpty = saved.empty;
  wizardFull = saved.full;
  for (uint8_t physical = 0; physical < SENSOR_COUNT; physical++)
    wizardMissing[physical] = saved.missing[physical];
  for (uint8_t sensor = 0; sensor < SENSOR_COUNT; sensor++) {
    baseline[sensor] = wizardEmpty.mean[sensor];
    baselineNoise[sensor] = wizardEmpty.range[sensor];
  }
  baselineValid = true;
  guidedCalibrationValid = true;
  calibrationSaved = true;
  return true;
}

void clearSavedCalibration() {
  Preferences prefs;
  prefs.begin("calibration", false);
  prefs.remove("wizard");
  prefs.end();
  calibrationSaved = false;
  loadDefaultCalibration();
  Out.println("saved calibration erased; firmware defaults loaded");
}

void startWizard() {
  if (!ensureSensorsInitialized()) return;
  streaming = false;
  wizardEmpty = VectorCapture();
  wizardFull = VectorCapture();
  for (uint8_t physical = 0; physical < SENSOR_COUNT; physical++)
    wizardMissing[physical] = VectorCapture();
  guidedCalibrationValid = false;
  wizardMissingPhysical = 0;
  wizardPhase = WIZARD_WAIT_EMPTY;
  Out.println("guided calibration started; use 'next', 'wizard cancel', or 'wizard print'");
  printWizardPrompt();
}

void advanceWizard() {
  if (!wizardActive()) {
    Out.println("no wizard active; type: wizard");
    return;
  }

  bool ok = false;
  if (wizardPhase == WIZARD_WAIT_EMPTY) {
    ok = captureVector(wizardEmpty, "ALL EMPTY");
    if (ok) {
      wizardPhase = WIZARD_WAIT_FULL;
      printWizardPrompt();
    }
    return;
  }
  if (wizardPhase == WIZARD_WAIT_FULL) {
    ok = captureVector(wizardFull, "ALL PRESENT");
    if (ok) {
      wizardMissingPhysical = 0;
      wizardPhase = WIZARD_WAIT_MISSING;
      printWizardPrompt();
    }
    return;
  }

  char name[32];
  snprintf(name, sizeof(name), "%s mm MISSING", PHYSICAL_LABELS[wizardMissingPhysical]);
  ok = captureVector(wizardMissing[wizardMissingPhysical], name);
  if (!ok) return;

  if (wizardMissingPhysical + 1 < SENSOR_COUNT) {
    const char *previous = PHYSICAL_LABELS[wizardMissingPhysical];
    wizardMissingPhysical++;
    Out.printf("replace %s mm; now remove %s mm\n",
               previous, PHYSICAL_LABELS[wizardMissingPhysical]);
    printWizardPrompt();
    return;
  }

  wizardPhase = WIZARD_IDLE;
  guidedCalibrationValid = true;
  baselineValid = true;
  for (uint8_t sensor = 0; sensor < SENSOR_COUNT; sensor++) {
    baseline[sensor] = wizardEmpty.mean[sensor];
    baselineNoise[sensor] = wizardEmpty.range[sensor];
  }
  Out.println("wizard complete; replace the 13 mm socket");
  saveCalibration();
  printWizardDefaults();
  updateDetectionDisplay(true);
}

void updateDetectionDisplay(bool force) {
  if (!baselineValid || otaInProgress || wizardActive()) return;
  (void)force;

  uint32_t values[SENSOR_COUNT] = {};
  uint8_t errors[SENSOR_COUNT] = {};
  if (!readAll(values, errors)) return;

  uint8_t presenceStrength[SENSOR_COUNT] = {};

  if (guidedCalibrationValid) {
    // Use the target coil's endpoints. The absent boundary is whichever of
    // all-empty and leave-one-out lies closer to all-present, so neighboring
    // sockets cannot make an absent position glow orange. No time filtering.
    for (uint8_t physical = 0; physical < SENSOR_COUNT; physical++) {
      const uint8_t sensor = PHYSICAL_TO_SENSOR[physical];
      const int32_t full = wizardFull.mean[sensor];
      const int32_t missing = wizardMissing[physical].mean[sensor];
      const int32_t empty = wizardEmpty.mean[sensor];
      const bool positive = full >= missing;
      const int32_t absentBoundary = positive ? max(empty, missing) : min(empty, missing);
      const int32_t span = full - absentBoundary;
      const int32_t numerator = (int32_t)values[sensor] - absentBoundary;
      if (abs(span) < 1) {
        presenceStrength[physical] = 0;
      } else {
        const int32_t scaled = numerator * 255LL / span;
        presenceStrength[physical] = constrain(scaled, 0, 255);
      }
    }
  } else {
    for (uint8_t physical = 0; physical < SENSOR_COUNT; physical++) {
      const uint8_t sensor = PHYSICAL_TO_SENSOR[physical];
      const int32_t delta = (int32_t)values[sensor] - (int32_t)baseline[sensor];
      detectionFilteredDelta[sensor] = delta;
      const uint32_t positive = max((int32_t)0, delta);
      const uint32_t threshold = detectionThreshold(sensor);
      presenceStrength[physical] = min((uint64_t)255,
          (uint64_t)positive * 255 / threshold);
    }
  }

  updateSocketSoundEvents(presenceStrength);
  klNoteStrength(presenceStrength);
  if (rainbowMode) {
    const uint32_t now = millis();
    bool allPresent = true;
    uint8_t missing = 0;
    for (uint8_t physical = 0; physical < SENSOR_COUNT; physical++) {
      allPresent &= socketAudioState[physical] == SOCKET_AUDIO_PRESENT;
      missing += socketAudioState[physical] == SOCKET_AUDIO_MISSING;
    }
    if (!allPresent) {
      mostMissing = max(mostMissing, missing);
      if (!manualCelebration) stopCelebration("socket lifted");
    } else if (mostMissing) {
      if (!manualCelebration && selectedCelebration != CELEBRATION_NONE)
        startCelebration(pickCelebration());
      mostMissing = 0;
    }

    // A full rack after a big return: the final socket's acknowledgement,
    // then its warm-white light expands both ways and turns into a rainbow,
    // which holds and then fades to dark.
    const uint32_t celebrating = wavePreviewPaused ? wavePreviewElapsedMs : celebrationStartedMs
        ? (uint32_t)max((int32_t)0, (int32_t)(now - celebrationStartedMs)) : UINT32_MAX;
    const uint32_t waveStart = activeWave.waveStartMs;
    const uint32_t waveEnd = waveStart + activeWave.waveMs;
    const uint32_t fadeEnd = waveFadeEnd(activeWave);
    const uint8_t opacity = waveOpacity(activeWave, celebrating);
    if (celebrationKind == 1 && wavePreviewPaused) {
      // Deterministic colour phase: revisiting a time restores the same frame.
      rainbowPhase = (uint64_t)celebrating * 65536 / 6400;
      if (celebrating < SOCKET_ARRIVAL_MS) {
        pixels.setBrightness(ledBrightness);
        pixels.clear();
        if (celebrating < SOCKET_ARRIVAL_ON_MS ||
            celebrating >= SOCKET_ARRIVAL_ON_MS + SOCKET_ARRIVAL_BLINK_MS)
          pixels.setPixelColor(lastSocketPlacedPhysical, pixels.Color(
              70 * opacity / 255, 45 * opacity / 255, 0, 220 * opacity / 255));
        showPixels();
      } else if (celebrating < waveEnd) {
        drawCompletionWave(now, celebrating < waveStart ? 0 : celebrating - waveStart, opacity);
      } else {
        updateRainbow(true, opacity);
      }
      return;  // Hold even the final black frame until explicitly released.
    }
    if (celebrationKind == 1 && celebrationStartedMs) {
      if (!waveFadeStartLogged && celebrating >= activeWave.fadeStartMs) {
        Out.printf("wave fade START at %lu ms (target %lu)\n", celebrating, activeWave.fadeStartMs);
        waveFadeStartLogged = true;
      }
      if (!waveFadeEndLogged && celebrating >= fadeEnd) {
        Out.printf("wave fade END at %lu ms (target %lu)\n", celebrating, fadeEnd);
        waveFadeEndLogged = true;
      }
    }
    if (celebrationKind == 1 && celebrationStartedMs && !celebrationSoundQueued) {
      queueSynth(SOUND_WAVE);
      celebrationSoundQueued = true;
    }
    if (celebrating < SOCKET_ARRIVAL_MS) {
      pixels.clear();
      drawSocketArrivals(now);
      if (celebrationKind == 1 && opacity < 255) {
        for (uint8_t led = 0; led < LED_COUNT; led++) {
          const uint32_t color = pixels.getPixelColor(led);
          pixels.setPixelColor(led, pixels.Color(
              ((color >> 16) & 255) * opacity / 255,
              ((color >> 8) & 255) * opacity / 255,
              (color & 255) * opacity / 255,
              (color >> 24) * opacity / 255));
        }
      }
      showPixels();
    } else if (celebrationKind != 1 &&
               celebrating < SOCKET_ARRIVAL_MS + celebrationShowMs(celebrationKind)) {
      if (!celebrationSoundQueued) {
        queueSynth(celebrationSound(celebrationKind));
        celebrationSoundQueued = true;
      }
      drawCelebration(celebrationKind, celebrating - SOCKET_ARRIVAL_MS);
    } else if (celebrationKind == 1 && celebrating < waveEnd) {
      drawCompletionWave(now, celebrating < waveStart ? 0 : celebrating - waveStart, opacity);
    } else if (celebrationKind == 1 && celebrating < waveTotalMs(activeWave)) {
      updateRainbow(false, opacity);
    } else {
      if (celebrationStartedMs) stopCelebration("finished");
      // Missing sockets pulse with 10-bit effective temporal dithering; a full
      // rack shows either dark or the configured idle mode (Rainbow / Backlight)
      // and snaps out of idle immediately when any socket is lifted.
      static uint8_t approachStreak[SENSOR_COUNT] = {};
      static uint32_t lastPulseDrawMs = 0;
      for (uint8_t physical = 0; physical < SENSOR_COUNT; physical++) {
        if (presenceStrength[physical] > SOUND_MISSING_THRESHOLD) {
          if (approachStreak[physical] < 255) approachStreak[physical]++;
        } else {
          approachStreak[physical] = 0;
        }
      }
      if (!force && now - lastPulseDrawMs < 16) return;
      lastPulseDrawMs = now;
      const bool demo = pulseDemoUntilMs && (int32_t)(pulseDemoUntilMs - now) > 0;
      if (!demo) pulseDemoUntilMs = 0;

      // NEO_GRBW wire order: [G, R, B, W] per pixel.
      uint16_t grbwQ2[LED_COUNT * 4] = {};
      const float bright = (float)ledBrightness / 255.0f;
      bool anyMissing = false;
      bool anyArrival = false;

      for (uint8_t physical = 0; physical < SENSOR_COUNT; physical++) {
        const bool missing = demo ? (pulseDemoMask >> physical) & 1
                                  : socketAudioState[physical] == SOCKET_AUDIO_MISSING;
        if (!missing) continue;
        anyMissing = true;
        const uint8_t strength = presenceStrength[physical];
        if (demo || approachStreak[physical] < 2 || !pulse.approachGlow) {
          const uint32_t since = demo ? pulseDemoSinceMs[physical] : socketMissingSinceMs[physical];
          const float level = pulseLevelFloat(pulse, now, now - since, physical);
          const float scale = (level / 255.0f) * bright;
          grbwQ2[physical * 4 + 0] = floatToQ2(((pulse.color >> 8) & 255) * scale);
          grbwQ2[physical * 4 + 1] = floatToQ2(((pulse.color >> 16) & 255) * scale);
          grbwQ2[physical * 4 + 2] = floatToQ2((pulse.color & 255) * scale);
          grbwQ2[physical * 4 + 3] = floatToQ2(pulse.white * scale);
        } else {
          // Once the socket approaches, replace the pulse with a live solid
          // fade from dim red to bright warm white immediately before seating.
          const float approach = constrain(
              (float)(strength - SOUND_MISSING_THRESHOLD) /
              (SOUND_PRESENT_THRESHOLD - SOUND_MISSING_THRESHOLD), 0.0f, 1.0f);
          grbwQ2[physical * 4 + 0] = floatToQ2(35.0f * approach * bright);
          grbwQ2[physical * 4 + 1] = floatToQ2((20.0f + 35.0f * approach) * bright);
          grbwQ2[physical * 4 + 2] = 0;
          grbwQ2[physical * 4 + 3] = floatToQ2(70.0f * approach * bright);
        }
      }

      // Overlay any active socket-arrival acknowledgement flash.
      for (uint8_t physical = 0; physical < SENSOR_COUNT; physical++) {
        const uint32_t started = socketArrivalStartedMs[physical];
        if (!started) continue;
        const uint32_t elapsed = now - started;
        if (elapsed >= SOCKET_ARRIVAL_MS) {
          socketArrivalStartedMs[physical] = 0;
          continue;
        }
        anyArrival = true;
        if (elapsed < SOCKET_ARRIVAL_ON_MS ||
            elapsed >= SOCKET_ARRIVAL_ON_MS + SOCKET_ARRIVAL_BLINK_MS) {
          grbwQ2[physical * 4 + 0] = floatToQ2(45.0f * bright);
          grbwQ2[physical * 4 + 1] = floatToQ2(70.0f * bright);
          grbwQ2[physical * 4 + 2] = 0;
          grbwQ2[physical * 4 + 3] = floatToQ2(220.0f * bright);
        } else {
          grbwQ2[physical * 4 + 0] = 0;
          grbwQ2[physical * 4 + 1] = 0;
          grbwQ2[physical * 4 + 2] = 0;
          grbwQ2[physical * 4 + 3] = 0;
        }
      }

      // Idle always-on mode when all 12 sockets are home and no arrival flash
      // is running. Lifting any socket snaps out of idle immediately.
      if (!anyMissing && !anyArrival && idleMode != IDLE_OFF && ledBrightness > 0 && idleBrightness > 0) {
        if (!idleStartedMs) idleStartedMs = now | 1;
        float fadeIn = min(1.0f, (float)(now - idleStartedMs) / 600.0f);
        if (idleMode == IDLE_MYSTERY) {
          // The show ends each period, so the first one comes 4:48 after the
          // rack is full, then every 5 minutes while it stays full.
          const uint32_t phase = (now - idleStartedMs) % MYSTERY_PERIOD_MS;
          const uint32_t start = MYSTERY_PERIOD_MS - MYSTERY_SHOW_MS;
          if (phase < start) {
            fadeIn = 0;
          } else {
            const uint32_t t = phase - start;
            fadeIn = min(1.0f, (float)t / MYSTERY_FADE_IN_MS);
            if (t > MYSTERY_SHOW_MS - MYSTERY_FADE_OUT_MS)
              fadeIn = min(fadeIn, (float)(MYSTERY_SHOW_MS - t) / MYSTERY_FADE_OUT_MS);
            fadeIn *= fadeIn;  // ease, so it creeps in and out of the dark
          }
        }
        if (idleMode == IDLE_RAINBOW || idleMode == IDLE_MYSTERY) {
          // Calm rainbow that visibly travels along the rack: one full lap
          // every 8 s (each colour steps one socket about every 0.7 s). 18 s
          // per lap was too slow to see as motion; it read as a static glow.
          const float baseHue = (float)(now % 8000) / 8000.0f;
          const float peak = (float)idleBrightness * bright * fadeIn;
          for (uint8_t led = 0; led < LED_COUNT; led++) {
            float r, g, b;
            startupHue(baseHue + (float)led / LED_COUNT, r, g, b);
            // Perceptual gamma so colours stay rich and smooth at ambient levels.
            r = (r / 255.0f); r *= r;
            g = (g / 255.0f); g *= g;
            b = (b / 255.0f); b *= b;
            grbwQ2[led * 4 + 0] = floatToQ2(g * peak);
            grbwQ2[led * 4 + 1] = floatToQ2(r * peak);
            grbwQ2[led * 4 + 2] = floatToQ2(b * peak);
            grbwQ2[led * 4 + 3] = 0;
          }
        } else if (idleMode == IDLE_BACKLIGHT) {
          const float scale = ((float)idleBrightness / 255.0f) * bright * fadeIn;
          for (uint8_t led = 0; led < LED_COUNT; led++) {
            if (idleColor == 0xFFFFFF) {
              // Dedicated warm-white die on SK6812 RGBW.
              grbwQ2[led * 4 + 0] = 0;
              grbwQ2[led * 4 + 1] = 0;
              grbwQ2[led * 4 + 2] = 0;
              grbwQ2[led * 4 + 3] = floatToQ2(255.0f * scale);
            } else {
              grbwQ2[led * 4 + 0] = floatToQ2(((idleColor >> 8) & 255) * scale);
              grbwQ2[led * 4 + 1] = floatToQ2(((idleColor >> 16) & 255) * scale);
              grbwQ2[led * 4 + 2] = floatToQ2((idleColor & 255) * scale);
              grbwQ2[led * 4 + 3] = 0;
            }
          }
        }
      } else {
        idleStartedMs = 0;
      }

      showPixelsFine(grbwQ2, force);
    }
    return;
  }
  if (!detectionDisplayEnabled) return;

  for (uint8_t physical = 0; physical < LED_COUNT; physical++) {
    const uint8_t strength = presenceStrength[physical];

    // Smooth confidence display: empty=dim red, threshold crossing=green.
    const uint8_t red = 28 - (uint16_t)strength * 28 / 255;
    const uint8_t green = (uint16_t)strength * 72 / 255;
    const uint8_t white = strength > 220 ? (strength - 220) / 3 : 0;
    pixels.setPixelColor(physical, pixels.Color(red, green, 0, white));
  }
  showPixels();
}

void updateRainbow(bool force, uint8_t opacity) {
  if (!rainbowMode || otaInProgress || wizardActive()) return;
  const uint32_t now = millis();
  if (!force && now - lastRainbowMs < 25) return;
  lastRainbowMs = now;
  if (!wavePreviewPaused) rainbowPhase += 256;  // One full rotation in about 6.4 seconds.
  pixels.setBrightness(ledBrightness);
  for (uint8_t led = 0; led < LED_COUNT; led++) {
    const uint16_t hue = rainbowPhase + (uint32_t)led * 65536 / LED_COUNT;
    const uint32_t color = pixels.gamma32(pixels.ColorHSV(hue));
    const uint8_t red = (color >> 16) & 0xFF;
    const uint8_t green = (color >> 8) & 0xFF;
    const uint8_t blue = color & 0xFF;
    pixels.setPixelColor(led, pixels.Color(
        (uint16_t)red * opacity / 255,
        (uint16_t)green * opacity / 255,
        (uint16_t)blue * opacity / 255));
  }
  showPixels();
}

void testLeds() {
  otaInProgress = true;  // Pause the live display during the blocking test.
  pixels.setBrightness(ledBrightness);
  const uint32_t colors[] = {
    pixels.Color(50, 0, 0, 0), pixels.Color(0, 50, 0, 0),
    pixels.Color(0, 0, 50, 0), pixels.Color(0, 0, 0, 50)
  };
  for (uint32_t color : colors) {
    setAllPixels(color);
    delay(350);
  }
  pixels.clear();
  for (uint8_t led = 0; led < LED_COUNT; led++) {
    pixels.clear();
    pixels.setPixelColor(led, pixels.Color(0, 40, 0, 4));
    showPixels();
    delay(100);
  }
  otaInProgress = false;
  if (baselineValid) updateDetectionDisplay(true);
  else showUncalibrated();
  Out.println("LED test complete: RGBW + D1..D12 chase");
}

bool readSensor(uint8_t sensor, uint32_t &value, uint8_t &errors) {
  const uint8_t chip = sensor / CHANNELS_PER_LDC;
  const uint8_t channel = sensor % CHANNELS_PER_LDC;
  const bool ok = tcaSelect(chip) && ldcReadChannel(channel, value, errors);
  tcaDisableAll();
  return ok;
}

void printSample(bool rawOnly = false) {
  uint32_t values[SENSOR_COUNT] = {};
  uint8_t errors[SENSOR_COUNT] = {};
  const bool ok = readAll(values, errors);
  sampleNumber++;
  if (listenedSensor >= 0) {
    const uint8_t i = listenedSensor;
    if (!ok || errors[i] == 0xFF) {
      Out.printf("%s mm | I2C READ FAILED\n", SOCKET_LABELS[i]);
      return;
    }
    if (!baselineValid || rawOnly) {
      Out.printf("%s mm | raw %lu%s\n", SOCKET_LABELS[i],
                    (unsigned long)values[i], errors[i] ? " | amplitude LOW" : "");
      return;
    }
    const int32_t delta = (int32_t)(values[i] - baseline[i]);
    if (!filterValid) {
      filteredDelta = delta;
      filterValid = true;
    } else {
      filteredDelta += (delta - filteredDelta) / 4;  // Calm 4-sample EMA.
    }
    const uint32_t magnitude = abs(filteredDelta);
    const uint32_t noise = max((uint32_t)1, baselineNoise[i]);
    const float ratio = (float)magnitude / noise;
    Out.printf("%s mm | change %+ld | baseline noise %lu | signal %.1fx noise%s\n",
                  SOCKET_LABELS[i], (long)filteredDelta, (unsigned long)noise,
                  ratio, errors[i] ? " | amplitude LOW" : "");
    return;
  }

  Out.printf("#%lu %s", (unsigned long)sampleNumber, ok ? "" : "I2C_ERROR ");
  for (uint8_t i = 0; i < SENSOR_COUNT; i++) {
    Out.printf("  %s:%lu", SOCKET_LABELS[i], (unsigned long)values[i]);
    if (baselineValid && !rawOnly) {
      const int32_t delta = (int32_t)(values[i] - baseline[i]);
      Out.printf("(%+ld)", (long)delta);
    }
    if (errors[i]) Out.printf("!%X", errors[i]);
  }
  Out.println();
}

void captureBaseline() {
  if (!ensureSensorsInitialized()) return;
  guidedCalibrationValid = false;
  constexpr uint8_t SAMPLE_COUNT = 64;
  uint64_t sums[SENSOR_COUNT] = {};
  uint32_t minima[SENSOR_COUNT];
  uint32_t maxima[SENSOR_COUNT] = {};
  for (uint8_t i = 0; i < SENSOR_COUNT; i++) minima[i] = UINT32_MAX;
  uint32_t values[SENSOR_COUNT];
  uint8_t errors[SENSOR_COUNT];
  uint8_t good = 0;
  Out.println("calibrating all 12 empty positions: hold everything still...");
  for (uint8_t n = 0; n < SAMPLE_COUNT; n++) {
    if (readAll(values, errors)) {
      for (uint8_t i = 0; i < SENSOR_COUNT; i++) {
        sums[i] += values[i];
        minima[i] = min(minima[i], values[i]);
        maxima[i] = max(maxima[i], values[i]);
      }
      good++;
    }
    showCalibrationProgress(n + 1, SAMPLE_COUNT);
    delay(10);
  }
  if (good < SAMPLE_COUNT * 9 / 10) {
    baselineValid = false;
    showUncalibrated();
    Out.printf("calibration FAILED: only %u/%u complete samples\n", good, SAMPLE_COUNT);
    return;
  }
  for (uint8_t i = 0; i < SENSOR_COUNT; i++) {
    baseline[i] = sums[i] / good;
    baselineNoise[i] = maxima[i] - minima[i];
  }
  baselineValid = true;
  filterValid = false;
  emptyCapture.valid = false;
  Out.printf("calibration complete from %u empty-board samples\n", good);
  Out.println("socket  baseline    noise-range  detect-at");
  for (uint8_t physical = 0; physical < SENSOR_COUNT; physical++) {
    const uint8_t sensor = PHYSICAL_TO_SENSOR[physical];
    Out.printf("%5s  %10lu  %11lu  +%lu\n", SOCKET_LABELS[sensor],
                  (unsigned long)baseline[sensor],
                  (unsigned long)baselineNoise[sensor],
                  (unsigned long)detectionThreshold(sensor));
  }
  updateDetectionDisplay(true);
}

// One-step calibration for a new board: measure the empty rack, then reuse the
// bench board's per-socket shifts (DEFAULT_* minus DEFAULT_EMPTY). Board-to-board
// offsets are millions of counts; the socket shifts should be nearly the same.
int32_t benchShift(uint32_t value, uint8_t sensor) {
  return (int32_t)value - (int32_t)DEFAULT_EMPTY[sensor];
}

void calibrateEmptyShift() {
  // If this board already has its own saved calibration (e.g. factory 2-point
  // or 14-step wizard), keep its measured per-slot shifts when re-zeroing on a
  // new surface instead of falling back to the prototype bench shifts.
  const bool keepOwnShifts =
      calibrationSaved && guidedCalibrationValid && wizardEmpty.valid && wizardFull.valid;
  int32_t savedFullShift[SENSOR_COUNT] = {};
  uint32_t savedFullRange[SENSOR_COUNT] = {};
  int32_t savedMissingShift[SENSOR_COUNT] = {};
  uint32_t savedMissingRange[SENSOR_COUNT] = {};
  if (keepOwnShifts) {
    for (uint8_t sensor = 0; sensor < SENSOR_COUNT; sensor++) {
      savedFullShift[sensor] = (int32_t)wizardFull.mean[sensor] - (int32_t)wizardEmpty.mean[sensor];
      savedFullRange[sensor] = wizardFull.range[sensor];
    }
    for (uint8_t physical = 0; physical < SENSOR_COUNT; physical++) {
      const uint8_t sensor = PHYSICAL_TO_SENSOR[physical];
      savedMissingShift[physical] =
          (int32_t)wizardMissing[physical].mean[sensor] - (int32_t)wizardEmpty.mean[sensor];
      savedMissingRange[physical] = wizardMissing[physical].range[sensor];
    }
  }

  captureBaseline();
  if (!baselineValid) return;
  wizardEmpty.valid = true;
  wizardFull.valid = true;
  for (uint8_t sensor = 0; sensor < SENSOR_COUNT; sensor++) {
    wizardEmpty.mean[sensor] = baseline[sensor];
    wizardEmpty.range[sensor] = baselineNoise[sensor];
    wizardFull.mean[sensor] =
        baseline[sensor] + (keepOwnShifts ? savedFullShift[sensor]
                                          : benchShift(DEFAULT_FULL[sensor], sensor));
    wizardFull.range[sensor] = keepOwnShifts ? savedFullRange[sensor] : DEFAULT_FULL_RANGE[sensor];
  }
  for (uint8_t physical = 0; physical < SENSOR_COUNT; physical++) {
    wizardMissing[physical] = VectorCapture();
    wizardMissing[physical].valid = true;
    const uint8_t sensor = PHYSICAL_TO_SENSOR[physical];
    wizardMissing[physical].mean[sensor] =
        baseline[sensor] + (keepOwnShifts ? savedMissingShift[physical]
                                          : benchShift(DEFAULT_MISSING_DIRECT[physical], sensor));
    wizardMissing[physical].range[sensor] =
        keepOwnShifts ? savedMissingRange[physical] : DEFAULT_MISSING_DIRECT_RANGE[physical];
  }
  guidedCalibrationValid = true;
  pendingCalCapture = wizardEmpty;
  pendingCalKind = 1;
  Out.println(keepOwnShifts
                  ? "empty-shift calibration: this rack's saved socket shifts re-anchored to empty"
                  : "empty-shift calibration: bench socket shifts applied to this board's empty rack");
  saveCalibration();
  updateDetectionDisplay(true);
}

// Mirror of calibrateEmptyShift() when all 12 sockets are already seated:
// measures the full rack and subtracts each slot's saved (or bench) shift to
// re-anchor the empty baseline without having to remove every socket first.
bool calibrateFullShift() {
  const bool keepOwnShifts =
      calibrationSaved && guidedCalibrationValid && wizardEmpty.valid && wizardFull.valid;
  int32_t savedFullShift[SENSOR_COUNT] = {};
  uint32_t savedEmptyRange[SENSOR_COUNT] = {};
  int32_t savedMissingShift[SENSOR_COUNT] = {};
  uint32_t savedMissingRange[SENSOR_COUNT] = {};
  if (keepOwnShifts) {
    for (uint8_t sensor = 0; sensor < SENSOR_COUNT; sensor++) {
      savedFullShift[sensor] = (int32_t)wizardFull.mean[sensor] - (int32_t)wizardEmpty.mean[sensor];
      savedEmptyRange[sensor] = wizardEmpty.range[sensor];
    }
    for (uint8_t physical = 0; physical < SENSOR_COUNT; physical++) {
      const uint8_t sensor = PHYSICAL_TO_SENSOR[physical];
      savedMissingShift[physical] =
          (int32_t)wizardMissing[physical].mean[sensor] - (int32_t)wizardEmpty.mean[sensor];
      savedMissingRange[physical] = wizardMissing[physical].range[sensor];
    }
  }

  VectorCapture captured;
  if (!captureVector(captured, "ALL PRESENT")) {
    Out.println("calibration FAILED: full-rack capture failed");
    return false;
  }

  wizardEmpty.valid = true;
  wizardFull = captured;
  for (uint8_t sensor = 0; sensor < SENSOR_COUNT; sensor++) {
    const int32_t shift =
        keepOwnShifts ? savedFullShift[sensor] : benchShift(DEFAULT_FULL[sensor], sensor);
    const uint32_t estEmpty = (uint32_t)((int32_t)captured.mean[sensor] - shift);
    wizardEmpty.mean[sensor] = estEmpty;
    wizardEmpty.range[sensor] =
        keepOwnShifts ? savedEmptyRange[sensor] : DEFAULT_EMPTY_RANGE[sensor];
    baseline[sensor] = estEmpty;
    baselineNoise[sensor] = wizardEmpty.range[sensor];
  }
  baselineValid = true;
  for (uint8_t physical = 0; physical < SENSOR_COUNT; physical++) {
    wizardMissing[physical] = VectorCapture();
    wizardMissing[physical].valid = true;
    const uint8_t sensor = PHYSICAL_TO_SENSOR[physical];
    wizardMissing[physical].mean[sensor] =
        wizardEmpty.mean[sensor] +
        (keepOwnShifts ? savedMissingShift[physical]
                       : benchShift(DEFAULT_MISSING_DIRECT[physical], sensor));
    wizardMissing[physical].range[sensor] =
        keepOwnShifts ? savedMissingRange[physical] : DEFAULT_MISSING_DIRECT_RANGE[physical];
  }
  guidedCalibrationValid = true;
  pendingCalCapture = captured;
  pendingCalKind = 2;
  Out.println(keepOwnShifts
                  ? "full-shift calibration: this rack's saved socket shifts re-anchored to full"
                  : "full-shift calibration: bench socket shifts applied to this board's full rack");
  saveCalibration();
  updateDetectionDisplay(true);
  return true;
}

// Completes a 2-point calibration started by either cal.empty (measureFull=true)
// or cal.full (measureFull=false). Validates all 12 slots before overwriting the
// already-saved Step 1 quick calibration.
bool calibratePairCapture(bool measureFull, String &errOut) {
  const uint8_t neededPrev = measureFull ? 1 : 2;
  if (pendingCalKind != neededPrev || !pendingCalCapture.valid) {
    errOut = measureFull ? "measure all sockets out first" : "measure all sockets in first";
    return false;
  }
  VectorCapture captured;
  if (!captureVector(captured, measureFull ? "ALL PRESENT" : "ALL EMPTY")) {
    errOut = "calibration failed: sensors did not answer";
    return false;
  }
  const VectorCapture &emptyVec = measureFull ? pendingCalCapture : captured;
  const VectorCapture &fullVec = measureFull ? captured : pendingCalCapture;

  Out.println("socket      empty        full      shift    noise    snr  status");
  bool allOk = true;
  String weakList;
  for (uint8_t physical = 0; physical < SENSOR_COUNT; physical++) {
    const uint8_t sensor = PHYSICAL_TO_SENSOR[physical];
    const int32_t delta = (int32_t)fullVec.mean[sensor] - (int32_t)emptyVec.mean[sensor];
    const uint32_t noise = max(emptyVec.range[sensor], fullVec.range[sensor]);
    const int32_t minDelta = max((int32_t)35000, (int32_t)(noise * 3));
    const float snr = noise > 0 ? (float)delta / (float)noise : 0.0f;
    const bool ok = delta >= minDelta;
    if (!ok) {
      allOk = false;
      if (weakList.length()) weakList += ", ";
      weakList += PHYSICAL_LABELS[physical];
      weakList += "mm";
    }
    Out.printf("%6s  %9lu  %10lu  %+9ld  %7lu  %5.1fx  %s\n",
               PHYSICAL_LABELS[physical],
               (unsigned long)emptyVec.mean[sensor],
               (unsigned long)fullVec.mean[sensor],
               (long)delta,
               (unsigned long)noise,
               snr,
               ok ? "OK" : "WEAK");
  }
  if (!allOk) {
    errOut = String("weak or missing socket(s): ") + weakList;
    Out.printf("calibration FAILED: %s\n", errOut.c_str());
    return false;
  }

  wizardEmpty = emptyVec;
  wizardFull = fullVec;
  for (uint8_t sensor = 0; sensor < SENSOR_COUNT; sensor++) {
    baseline[sensor] = wizardEmpty.mean[sensor];
    baselineNoise[sensor] = wizardEmpty.range[sensor];
  }
  for (uint8_t physical = 0; physical < SENSOR_COUNT; physical++) {
    wizardMissing[physical] = VectorCapture();
    wizardMissing[physical].valid = true;
    const uint8_t sensor = PHYSICAL_TO_SENSOR[physical];
    const int32_t delta = (int32_t)wizardFull.mean[sensor] - (int32_t)wizardEmpty.mean[sensor];
    int32_t crosstalk = benchShift(DEFAULT_MISSING_DIRECT[physical], sensor);
    if (crosstalk < 0) crosstalk = 0;
    if (crosstalk > delta / 6) crosstalk = delta / 6;
    wizardMissing[physical].mean[sensor] = wizardEmpty.mean[sensor] + crosstalk;
    wizardMissing[physical].range[sensor] = wizardEmpty.range[sensor];
  }
  guidedCalibrationValid = true;
  baselineValid = true;
  pendingCalKind = 0;
  Out.println("two-point calibration: empty + full measured on this rack");
  saveCalibration();
  updateDetectionDisplay(true);
  return true;
}

// Second half of 2-point factory calibration: measure all 12 sockets seated in
// this unit so per-slot coil/print/socket-depth variance is calibrated out.
void calibrateFullCapture() {
  if (!wizardEmpty.valid) {
    Out.println("calibration FAILED: run 'calibrate empty' first");
    return;
  }
  VectorCapture captured;
  if (!captureVector(captured, "ALL PRESENT")) {
    Out.println("calibration FAILED: full-rack capture failed");
    return;
  }

  Out.println("socket      empty        full      shift    noise    snr  status");
  bool allOk = true;
  String weakList;
  for (uint8_t physical = 0; physical < SENSOR_COUNT; physical++) {
    const uint8_t sensor = PHYSICAL_TO_SENSOR[physical];
    const int32_t delta = (int32_t)captured.mean[sensor] - (int32_t)wizardEmpty.mean[sensor];
    const uint32_t noise = max(wizardEmpty.range[sensor], captured.range[sensor]);
    const int32_t minDelta = max((int32_t)35000, (int32_t)(noise * 3));
    const float snr = noise > 0 ? (float)delta / (float)noise : 0.0f;
    const bool ok = delta >= minDelta;
    if (!ok) {
      allOk = false;
      if (weakList.length()) weakList += ", ";
      weakList += PHYSICAL_LABELS[physical];
      weakList += "mm";
    }
    Out.printf("%6s  %9lu  %10lu  %+9ld  %7lu  %5.1fx  %s\n",
               PHYSICAL_LABELS[physical],
               (unsigned long)wizardEmpty.mean[sensor],
               (unsigned long)captured.mean[sensor],
               (long)delta,
               (unsigned long)noise,
               snr,
               ok ? "OK" : "WEAK");
  }

  if (!allOk) {
    Out.printf("calibration FAILED: weak or missing socket(s): %s\n", weakList.c_str());
    return;
  }

  wizardFull = captured;
  for (uint8_t physical = 0; physical < SENSOR_COUNT; physical++) {
    wizardMissing[physical] = VectorCapture();
    wizardMissing[physical].valid = true;
    const uint8_t sensor = PHYSICAL_TO_SENSOR[physical];
    const int32_t delta = (int32_t)wizardFull.mean[sensor] - (int32_t)wizardEmpty.mean[sensor];
    int32_t crosstalk = benchShift(DEFAULT_MISSING_DIRECT[physical], sensor);
    if (crosstalk < 0) crosstalk = 0;
    if (crosstalk > delta / 6) crosstalk = delta / 6;
    wizardMissing[physical].mean[sensor] = wizardEmpty.mean[sensor] + crosstalk;
    wizardMissing[physical].range[sensor] = wizardEmpty.range[sensor];
  }
  guidedCalibrationValid = true;
  baselineValid = true;
  Out.println("two-point calibration: empty + full measured on this rack");
  saveCalibration();
  updateDetectionDisplay(true);
}

int findSensor(String label) {
  label.trim();
  if (label.endsWith("mm")) {
    label.remove(label.length() - 2);
    label.trim();
  }
  for (uint8_t i = 0; i < SENSOR_COUNT; i++) {
    if (label == SOCKET_LABELS[i]) return i;
  }
  return -1;
}

void selectListen(String argument) {
  argument.trim();
  if (!argument.length()) {
    Out.printf("listening=%s\n", listenedSensor >= 0 ? SOCKET_LABELS[listenedSensor] : "all");
    return;
  }
  if (argument == "all") {
    listenedSensor = -1;
    filterValid = false;
    Out.println("listening=all (verbose diagnostic output)");
    return;
  }
  const int sensor = findSensor(argument);
  if (sensor < 0) {
    Out.println("socket sizes: 4 4.5 5 5.5 6 7 8 9 10 11 12 13 | all");
    return;
  }
  listenedSensor = sensor;
  filterValid = false;
  Out.printf("listening=%s mm; remove the socket and run 'measure empty'\n",
                SOCKET_LABELS[listenedSensor]);
}

CaptureStats captureSelected(const char *name) {
  CaptureStats stats;
  if (!ensureSensorsInitialized()) return stats;
  if (listenedSensor < 0) {
    Out.println("select one socket first: listen <size>");
    return stats;
  }

  constexpr uint16_t SAMPLE_COUNT = 128;
  stats.sensor = listenedSensor;
  stats.minimum = UINT32_MAX;
  double mean = 0;
  double m2 = 0;

  streaming = false;
  filterValid = false;
  Out.printf("measuring %s, %s mm: hold everything still...\n",
                name, SOCKET_LABELS[listenedSensor]);

  for (uint16_t attempt = 0; attempt < SAMPLE_COUNT; attempt++) {
    uint32_t value = 0;
    uint8_t errors = 0;
    if (readSensor(listenedSensor, value, errors)) {
      stats.samples++;
      const double delta = value - mean;
      mean += delta / stats.samples;
      m2 += delta * (value - mean);
      stats.minimum = min(stats.minimum, value);
      stats.maximum = max(stats.maximum, value);
      if (errors & 0x1) stats.amplitudeWarnings++;
    }
    delay(5);
  }

  if (stats.samples < SAMPLE_COUNT * 9 / 10) {
    Out.printf("%s FAILED: only %u/%u readable samples\n",
                  name, stats.samples, SAMPLE_COUNT);
    return stats;
  }

  if (stats.minimum == 0 && stats.maximum == 0) {
    Out.printf("%s FAILED: sensor returned only zero; run 'diag'\n", name);
    return stats;
  }

  stats.valid = true;
  stats.mean = mean;
  stats.stddev = stats.samples > 1 ? sqrt(m2 / (stats.samples - 1)) : 0;
  Out.printf("%s %s mm | mean %.0f | jitter ±%.0f | range %lu%s\n",
                name, SOCKET_LABELS[listenedSensor], stats.mean, stats.stddev,
                (unsigned long)(stats.maximum - stats.minimum),
                stats.amplitudeWarnings ? " | amplitude LOW" : "");
  return stats;
}

void measure(String state) {
  state.trim();
  if (state == "empty") {
    emptyCapture = captureSelected("EMPTY");
    if (emptyCapture.valid)
      Out.println("now place the socket, keep hands away, then run: measure socket");
    return;
  }
  if (state == "socket" || state == "present") {
    if (!emptyCapture.valid || emptyCapture.sensor != listenedSensor) {
      Out.println("first remove the socket and run: measure empty");
      return;
    }
    const CaptureStats present = captureSelected("SOCKET");
    if (!present.valid) return;
    const double shift = present.mean - emptyCapture.mean;
    const double pooledNoise = sqrt((emptyCapture.stddev * emptyCapture.stddev +
                                     present.stddev * present.stddev) / 2.0);
    const double separation = fabs(shift) / max(1.0, pooledNoise);
    const char *verdict = separation >= 5.0 ? "CLEARLY DISTINGUISHABLE" :
                          separation >= 3.0 ? "MARGINAL / PROMISING" :
                                              "NOT RELIABLY DISTINGUISHABLE";
    Out.println();
    Out.printf("RESULT %s mm | mean shift %+.0f | separation %.1fx noise\n",
                  SOCKET_LABELS[listenedSensor], shift, separation);
    Out.printf("VERDICT: %s\n", verdict);
    Out.println("repeat measure empty/socket once to check repeatability");
    return;
  }
  Out.println("usage: measure empty | measure socket");
}

void scanBus() {
  tcaDisableAll();
  Out.println("main I2C scan:");
  uint8_t found = 0;
  for (uint8_t address = 1; address < 127; address++) {
    Wire.beginTransmission(address);
    if (Wire.endTransmission() == 0) {
      Out.printf("  0x%02X%s\n", address, address == TCA_ADDR ? " TCA9548A" : "");
      found++;
    }
  }
  if (!found) Out.println("  no devices");
  for (uint8_t chip = 0; chip < LDC_COUNT; chip++) probeLdc(chip);
  tcaDisableAll();
}

void printDiagnostics() {
  for (uint8_t chip = 0; chip < LDC_COUNT; chip++) {
    uint16_t status = 0, config = 0, mux = 0;
    if (!tcaSelect(chip)) {
      Out.printf("LDC%d: mux select FAILED\n", chip + 1);
      continue;
    }
    delay(30);  // Let errors latch after any preceding DATA reads.
    const bool ok = ldcRead16(0x18, status) && ldcRead16(0x1A, config) &&
                    ldcRead16(0x1B, mux);
    if (!ok) {
      Out.printf("LDC%d: register read FAILED\n", chip + 1);
      continue;
    }
    Out.printf("LDC%d status=0x%04X err_ch=%u%s%s%s%s%s%s config=0x%04X mux=0x%04X\n",
                  chip + 1, status, status >> 14,
                  status & (1u << 13) ? " UR" : "",
                  status & (1u << 12) ? " OR" : "",
                  status & (1u << 11) ? " WD" : "",
                  status & (1u << 10) ? " AMP_HIGH" : "",
                  status & (1u << 9) ? " AMP_LOW" : "",
                  status & (1u << 8) ? " ZERO" : "", config, mux);
  }
  tcaDisableAll();
}

void printStatus() {
  Out.print("glitches (rejected conversions, raw/err of last):");
  for (uint8_t sensor = 0; sensor < SENSOR_COUNT; sensor++) {
    Out.printf(" %s:%lu", SOCKET_LABELS[sensor], (unsigned long)sensorGlitches[sensor]);
    if (sensorGlitches[sensor])
      Out.printf("(%lu/0x%X)", (unsigned long)lastGlitchRaw[sensor], lastGlitchErrors[sensor]);
  }
  Out.println();
  const char *calibration = guidedCalibrationValid ? "guided" :
                            baselineValid ? "empty-only" : "none";
  const char *ledMode = rainbowMode ? "rainbow" :
                        detectionDisplayEnabled ? "detection" : "off";
  Out.printf("sensors=%s stream=%s listen=%s calibration=%s wizard=%s LEDs=%s brightness=%u drive=%u settle=%u SDA=%u SCL=%u uptime=%lus\n",
                sensorsInitialized ? "ready" : "not-initialized",
                streaming ? "on" : "off",
                listenedSensor >= 0 ? SOCKET_LABELS[listenedSensor] : "all",
                calibration, wizardActive() ? "active" : "idle",
                ledMode, ledBrightness,
                driveCode, settleCount, SDA_PIN, SCL_PIN, millis() / 1000);
  Out.printf("sound=%s volume=%u/255 I2S=%s BCLK=%u LRC=%u DIN=%u\n",
             soundEnabled ? "on" : "off", soundVolume,
             audioReady ? "ready" : "FAILED",
             I2S_BCLK_PIN, I2S_LRC_PIN, I2S_DOUT_PIN);
  Out.printf("clips: place=%s remove=%s (ms; tack=fallback) heap=%u maxAlloc=%u\n",
             clips[SOUND_PLACE].data ? String(clipMs(SOUND_PLACE)).c_str() : "flash-default",
             clips[SOUND_REMOVE].data ? String(clipMs(SOUND_REMOVE)).c_str() : "tack",
             ESP.getFreeHeap(), ESP.getMaxAllocHeap());
  scanBus();
  printDiagnostics();
  printSample();
}

void printWelcome() {
  Out.println();
  Out.println(R"( ____             _        _      ___                        _              )");
  Out.println(R"(/ ___|  ___   ___| | _____| |_   / _ \ _ __ __ _  __ _ _ __ (_)_______ _ __ )");
  Out.println(R"(\___ \ / _ \ / __| |/ / _ \ __| | | | | '__/ _` |/ _` | '_ \| |_  / _ \ '__|)");
  Out.println(R"( ___) | (_) | (__|   <  __/ |_  | |_| | | | (_| | (_| | | | | |/ /  __/ |   )");
  Out.println(R"(|____/ \___/ \___|_|\_\___|\__|  \___/|_|  \__, |\__,_|_| |_|_/___\___|_|   )");
  Out.println(R"(                                           |___/                            )");
  Out.println();
  Out.println("cal:    calibrate empty | calibrate full (2-point: empty then all 12 in, saved) | wizard | next | wizard <print|cancel|reset> | calibrate (empty-only, RAM)");
  Out.println("sensor: listen <4|4.5|...|13|all> | measure <empty|socket>");
  Out.println("live:   once | stream");
  Out.println("LEDs:   led <on|off|test> | brightness <0-255> | startup [1-3] (play greeting; 1 sunrise 2 strum 3 harp)");
  Out.println("sound:  sound <tack|place|remove|on|off> | volume <0-255> (255 = 1 W speaker limit) | beep [hz] [ms] (test tone, 2000 1000)");
  Out.println("party:  celebrate [1-5] (1 wave, 2 twinkle, 3 fireworks, 4 fanfare, 5 glissando; saved selection on a full rack)");
  Out.println("tune:   drive <0-31> | settle <2-65535> | init");
#ifdef WORKSHOP_BUILD
  Out.printf("web:    http://%s.local/ sound lab, /wave, /pulse (or join Wi-Fi %s, http://192.168.4.1/)\n", HOSTNAME, AP_SSID);
  Out.println("wifi:   wifi (status, scan, retry if offline)");
#endif
  Out.println("prod:   selftest (one JSON line) | settings reset (factory settings; calibration kept)");
  Out.println("i2c:    scan | diag");
  Out.println("info:   ? | h | help");
  Out.printf("pins:   SDA=GPIO%d SCL=GPIO%d, TCA=0x%02X, LDC=0x%02X behind mux 0-2\n",
                SDA_PIN, SCL_PIN, TCA_ADDR, LDC_ADDR);
#ifdef WORKSHOP_BUILD
  Out.println("build:  workshop (Wi-Fi, OTA, telnet, web tools)");
#else
  Out.println("build:  release (USB serial + BLE only)");
#endif
}

void handleLine(String line) {
  line.trim();
  String command = line;
  command.toLowerCase();
  if (!command.length()) return;
  if (command == "celebrate" || command.startsWith("celebrate ")) {
    const int kind = command.length() > 10 ? command.substring(10).toInt() : pickCelebration();
    if (kind < 1 || kind > CELEBRATION_MAX || kind == CELEBRATION_NONE) { Out.println("celebrate <1-5,7-9>"); return; }
    if (lastSocketPlacedPhysical < 0) lastSocketPlacedPhysical = LED_COUNT / 2;
    startCelebration(kind, true);
    return;
  }
  if (command == "h" || command == "help") printWelcome();
  else if (command == "?") printStatus();
  else if (command == "scan") scanBus();
  else if (command == "diag") printDiagnostics();
  else if (command == "once") printSample();
  else if (command == "measure" || command.startsWith("measure ")) {
    measure(command.length() > 7 ? command.substring(8) : "");
  }
  else if (command == "listen" || command.startsWith("listen ")) {
    selectListen(command.length() > 6 ? command.substring(7) : "");
  } else if (command == "watch" || command.startsWith("watch ")) {
    selectListen(command.length() > 5 ? command.substring(6) : "");
  }
  else if (command == "stream" || command == "s") {
    streaming = !streaming;
    Out.printf("stream=%s\n", streaming ? "on" : "off");
  } else if (command == "wizard" || command == "wizard start") {
    startWizard();
  } else if (command == "next" || command == "wizard next") {
    advanceWizard();
  } else if (command == "wizard print") {
    printWizardDefaults();
  } else if (command == "wizard reset") {
    clearSavedCalibration();
    updateDetectionDisplay(true);
  } else if (command == "wizard cancel") {
    wizardPhase = WIZARD_IDLE;
    Out.println("wizard cancelled");
    if (baselineValid) updateDetectionDisplay(true);
    else showUncalibrated();
  } else if (command == "calibrate empty") {
    calibrateEmptyShift();
  } else if (command == "calibrate full") {
    calibrateFullCapture();
  } else if (command == "calibrate" || command == "zero" || command == "z") {
    captureBaseline();
  } else if (command == "led test") {
    testLeds();
#ifdef WORKSHOP_BUILD
  } else if (command == "wifi") {
    if (WiFi.status() == WL_CONNECTED)
      Out.printf("wifi: connected to %s as %s\n", WiFi.SSID().c_str(), WiFi.localIP().toString().c_str());
    scanWifi();
    if (WiFi.status() != WL_CONNECTED) startWifi();
#endif
  } else if (command == "selftest") {
    printSelftest();
  } else if (command == "settings reset") {
    resetSettings();
  } else if (command == "startup" || command.startsWith("startup ")) {
    const int theme = command == "startup" ? selectedStartup : command.substring(8).toInt();
    if (theme < 1 || theme > STARTUP_COUNT) {
      Out.printf("startup theme must be 1-%u\n", STARTUP_COUNT);
    } else {
      Out.printf("startup %d %s\n", theme, STARTUP_NAMES[theme]);
      startStartup(theme);
    }
  } else if (command == "sound test" || command == "sound tack" ||
             command == "sound place" || command == "sound remove") {
    const String name = command.substring(6) == "test" ? "tack" : command.substring(6);
    playSound(soundSlotFromName(name));
    Out.printf(audioReady ? "playing %s\n" : "sound FAILED: I2S not ready\n", name.c_str());
  } else if (command == "sound on") {
    soundEnabled = true;
    for (uint8_t physical = 0; physical < SENSOR_COUNT; physical++)
      socketAudioState[physical] = SOCKET_AUDIO_UNKNOWN;
    saveSoundSettings();
    Out.println("sound=on");
  } else if (command == "sound off") {
    soundEnabled = false;
    if (soundQueue) xQueueReset(soundQueue);
    saveSoundSettings();
    Out.println("sound=off");
  } else if (command == "beep" || command.startsWith("beep ")) {
    int hz = 2000, ms = 1000;
    sscanf(command.c_str() + 4, "%d %d", &hz, &ms);
    hz = constrain(hz, 100, 15000);
    ms = constrain(ms, 10, 5000);
    if (!audioReady || !soundQueue) { Out.println("beep FAILED: I2S not ready"); return; }
    SoundRequest request = {};
    request.slot = SOUND_BEEP;
    request.volumeCategory = VOL_IDENTIFY;
    request.beepHz = hz;
    request.beepMs = ms;
    xQueueSend(soundQueue, &request, 0);
    Out.printf("beep %d Hz %d ms at volume %u\n", hz, ms, soundVolume);
  } else if (command.startsWith("volume ")) {
    const uint8_t v = constrain(command.substring(7).toInt(), 0, 255);
    soundVolume = v;
    placeVolume = v;
    removeVolume = v;
    celebrationVolume = v;
    startupVolume = v;
    saveSoundSettings();
    Out.printf("volume=%u\n", soundVolume);
  } else if (command == "rainbow" || command == "led rainbow") {
    detectionDisplayEnabled = true;
    rainbowMode = true;
    updateDetectionDisplay(true);
    Out.println("LED mode=automatic rainbow/missing");
  } else if (command == "led on") {
    detectionDisplayEnabled = true;
    rainbowMode = true;
    if (baselineValid) updateDetectionDisplay(true);
    else showUncalibrated();
    Out.println("LED mode=automatic rainbow/missing");
  } else if (command == "led off" || command == "off") {
    detectionDisplayEnabled = false;
    rainbowMode = false;
    pixels.clear();
    showPixels();
    Out.println("LED detection display=off");
  } else if (command.startsWith("brightness ") || command.startsWith("b ")) {
    const int space = command.indexOf(' ');
    ledBrightness = constrain(command.substring(space + 1).toInt(), 0, 255);
    pixels.setBrightness(ledBrightness);
    if (baselineValid) updateDetectionDisplay(true);
    else showUncalibrated();
    Out.printf("brightness=%u\n", ledBrightness);
  } else if (command == "init") {
    baselineValid = false;
    guidedCalibrationValid = false;
    emptyCapture.valid = false;
    Out.printf("init=%s\n", configureAll() ? "OK" : "FAILED");
    showUncalibrated();
  } else if (command.startsWith("drive ")) {
    const int requested = command.substring(6).toInt();
    if (requested < 0 || requested > 31) {
      Out.println("drive range: 0-31");
    } else {
      driveCode = requested;
      baselineValid = false;
      guidedCalibrationValid = false;
      Out.printf("drive=%u; reconfiguring: %s\n", driveCode,
                    configureAll() ? "OK" : "FAILED");
      showUncalibrated();
    }
  } else if (command.startsWith("settle ")) {
    const long requested = command.substring(7).toInt();
    if (requested < 2 || requested > 65535) {
      Out.println("settle range: 2-65535");
    } else {
      settleCount = requested;
      baselineValid = false;
      guidedCalibrationValid = false;
      Out.printf("settle=%u; reconfiguring: %s\n", settleCount,
                    configureAll() ? "OK" : "FAILED");
      showUncalibrated();
    }
  } else {
    Out.printf("unknown: %s (h for help)\n", line.c_str());
  }
}

bool savePulseSettings(const PulseSettings &candidate) {
  Preferences prefs;
  if (!prefs.begin("pulse", false)) return false;
  const size_t written = prefs.putBytes("v1", &candidate, sizeof(candidate));
  prefs.end();
  if (written != sizeof(candidate)) return false;
  savedPulse = candidate;
  return true;
}

// Editor preview: for `ms` (max 60 s; the editor keeps renewing it) the LEDs
// in `mask` pulse as missing sockets and the rest stay dark, whatever is in
// the rack. A spot newly added to the mask counts as lifted now (its delay and
// fade-in replay); `restart` replays them for every spot. ms = 0 stops.
void setPulseDemo(uint32_t ms, uint16_t mask, bool restart) {
  ms = min(ms, (uint32_t)60000);
  const uint32_t now = millis();
  const bool running = pulseDemoUntilMs && (int32_t)(pulseDemoUntilMs - now) > 0;
  const uint16_t previous = running && !restart ? pulseDemoMask : 0;
  for (uint8_t physical = 0; physical < SENSOR_COUNT; physical++)
    if ((mask >> physical) & 1 && !((previous >> physical) & 1)) pulseDemoSinceMs[physical] = now;
  pulseDemoMask = ms ? mask & 0xFFF : 0;
  if (ms && celebrationStartedMs) stopCelebration("pulse demo");
  pulseDemoUntilMs = ms ? (now + ms) | 1 : 0;
}

const char *const PULSE_FIELDS[PULSE_FIELD_COUNT] = { "style", "curve", "periodMs", "peak",
    "floor", "gamma", "color", "white", "dutyPercent", "delayMs", "fadeInMs", "spreadMs",
    "approachGlow" };
uint32_t PulseSettings::*const PULSE_MEMBERS[PULSE_FIELD_COUNT] = {
    &PulseSettings::style, &PulseSettings::curve, &PulseSettings::periodMs,
    &PulseSettings::peak, &PulseSettings::floor, &PulseSettings::gamma,
    &PulseSettings::color, &PulseSettings::white, &PulseSettings::dutyPercent,
    &PulseSettings::delayMs, &PulseSettings::fadeInMs, &PulseSettings::spreadMs,
    &PulseSettings::approachGlow };

#include "karbo_ble.h"
#ifdef WORKSHOP_BUILD
#include "workshop_net.h"
#endif

const char *resetReasonName(esp_reset_reason_t reason) {
  switch (reason) {
    case ESP_RST_POWERON: return "poweron";
    case ESP_RST_SW: return "software";
    case ESP_RST_PANIC: return "panic";
    case ESP_RST_INT_WDT: case ESP_RST_TASK_WDT: case ESP_RST_WDT: return "watchdog";
    case ESP_RST_BROWNOUT: return "brownout";
    case ESP_RST_USB: return "usb";
    case ESP_RST_EXT: return "external";
    default: return "other";
  }
}

// One JSON line for tools/factory.py: identity, chips, counters, presence.
// Probes the I2C chips live, so a board that lost its bus reads false here.
void printSelftest() {
  JsonDocument doc;
  JsonObject hello = doc.to<JsonObject>();
  klWriteHello(hello);
  doc.remove("caps");
  doc.remove("sockets");
  doc["selftest"] = 1;
  doc["workshop"] =
#ifdef WORKSHOP_BUILD
      true;
#else
      false;
#endif
  doc["uptime"] = millis() / 1000;
  doc["reset"] = resetReasonName(esp_reset_reason());
  doc["tca"] = tcaDisableAll();
  JsonArray ldc = doc["ldc"].to<JsonArray>();
  for (uint8_t chip = 0; chip < LDC_COUNT; chip++) ldc.add(probeLdc(chip, false));
  tcaDisableAll();
  doc["sensors"] = sensorsInitialized;
  doc["audio"] = audioReady;
  doc["ledSpi"] = ledSpi != nullptr;
  doc["calibration"] = klCalibration();
  doc["present"] = klPresentMask();
  JsonArray strength = doc["strength"].to<JsonArray>();
  JsonArray glitches = doc["glitches"].to<JsonArray>();
  for (uint8_t physical = 0; physical < SENSOR_COUNT; physical++) {
    strength.add(klStrength[physical]);
    glitches.add(sensorGlitches[PHYSICAL_TO_SENSOR[physical]]);
  }
  doc["volume"] = soundVolume;
  doc["heap"] = ESP.getFreeHeap();
  serializeJson(doc, Out);
  Out.println();
}

// Factory settings for shipping: name, lights, sound, pulse. Keeps calibration.
void resetSettings() {
  klFactoryReset();
  Out.println("settings reset to factory defaults (calibration kept)");
}

void pollInput() {
  auto feed = [](char c) {
    if (c == '\n' || c == '\r') {
      if (inputLine.length()) {
        handleLine(inputLine);
        inputLine = "";
      }
    } else if (inputLine.length() < 96) {
      inputLine += c;
    }
  };
  while (Serial.available()) feed(Serial.read());
#ifdef WORKSHOP_BUILD
  if (telnetClient && telnetClient.connected())
    while (telnetClient.available()) feed(telnetClient.read());
#endif
}

void setup() {
  Serial.setTxBufferSize(2048);
  Serial.begin(115200);
  // The greeting comes first, so plugging in is answered at once: only the
  // settings it needs (sound, lights, theme) and the audio driver before it.
  pixels.begin();
  initLedSpi();
  pixels.clear();
  showPixels(true);
  klLoadDeviceSettings();
  loadSoundSettings();
  audioReady = initializeAudio();
  startStartupInBackground(selectedStartup);
  const uint32_t greetingAtMs = millis();

  bootHeartbeat();  // WeAct blue LED: alive even if the LED chain is dead.
  if (!startupInTask) showUncalibrated();
  delay(600);       // Lets the host open the USB serial port before the banner.
  printWelcome();
  Out.printf("greeting %s at %lu ms after boot (led=%s)\n", STARTUP_NAMES[selectedStartup],
             (unsigned long)greetingAtMs, ledSpi ? "spi2-dma" : "rmt-fallback");

  Wire.begin(SDA_PIN, SCL_PIN);
  Wire.setClock(100000);  // Conservative for first power-up and reworked headers.
  Wire.setTimeOut(25);    // A damaged peripheral must not wedge the ESP32.

  clipStorageReady = LittleFS.begin(true);  // Formats the spiffs partition on first boot.
  if (audioReady && clipStorageReady) loadSavedClips();
#ifndef WORKSHOP_BUILD
  if (clipStorageReady) {
    LittleFS.end();
    clipStorageReady = false;
  }
#endif
  Out.printf("audio I2S=%s BCLK=%u LRC=%u DIN=%u rate=%luHz tack=%ums\n",
             audioReady ? "ready" : "FAILED",
             I2S_BCLK_PIN, I2S_LRC_PIN, I2S_DOUT_PIN,
             (unsigned long)AUDIO_SAMPLE_RATE,
             (unsigned)(TACK_PCM_LEN * 1000 / 2 / AUDIO_SAMPLE_RATE));

  klSetup();
#ifdef WORKSHOP_BUILD
  startWifi();  // Returns at once; serviceWifi() joins in the background.
#endif
  const bool sensorOk = configureAll();
  const char *calibrationSource = sensorOk ? loadCalibration() : "not-loaded";
  if (sensorOk && !startupInTask && startupTheme == STARTUP_OFF) updateDetectionDisplay(true);
  Out.printf("sensor init=%s; calibration=%s; ready\n",
             sensorOk ? "OK" : "FAILED", calibrationSource);
}

// Saved wizard result, else firmware defaults. Returns where it came from.
const char *loadCalibration() {
  if (loadSavedCalibration()) return "saved";
  loadDefaultCalibration();
  return "firmware-defaults";
}

// Boot init sometimes fails right after a USB upload; without this the rack
// stays dark until someone types a command.
void retrySensorInit() {
  static uint32_t lastTryMs = 0;
  if (sensorsInitialized || baselineValid || wizardActive() || millis() - lastTryMs < 2000) return;
  lastTryMs = millis();
  if (configureAll()) Out.printf("sensor init retry=OK; calibration=%s\n", loadCalibration());
}

void loop() {
#ifdef WORKSHOP_BUILD
  serviceWifi();
  ArduinoOTA.handle();
  handleTelnet();
  if (webStarted) web.handleClient();
#endif
  klService();
  pollInput();
  retrySensorInit();
  if (!drawStartup() && !klDrawIdentify()) updateDetectionDisplay();
  if (streaming && millis() - lastPrintMs >= 250) {
    lastPrintMs = millis();
    printSample();
  }
}
