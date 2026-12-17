// Power-on greetings: a short sound and a matching light show per theme.
// Plain C++ (no Arduino), so tests/startup_preview.cpp renders them on the Mac.
//
// Sound: renderStartupSound() emits mono samples at STARTUP_RATE through a
// callback. Integer synthesis (the C3 has no FPU): phase accumulators into a
// sine table, envelopes as Q30 multipliers per sample.
// Lights: renderStartupLights() fills RGBW for one instant, so the caller just
// loops on the clock. Values are full-scale; the caller applies brightness.
#pragma once
#include <math.h>
#include <stdint.h>

constexpr uint8_t STARTUP_OFF = 0;
constexpr uint8_t STARTUP_COUNT = 3;  // Themes 1..3; 0 = silent and dark.
constexpr uint8_t DEFAULT_STARTUP = 2;  // Strum.
constexpr uint32_t STARTUP_RATE = 24000;
constexpr uint8_t STARTUP_LEDS = 12;
static const char *const STARTUP_NAMES[STARTUP_COUNT + 1] = {
  "off", "sunrise", "strum", "harp"
};
static const uint16_t STARTUP_MS[STARTUP_COUNT + 1] = { 0, 3200, 2100, 2200 };

enum StartupTimbre : uint8_t {
  TIMBRE_EPIANO,   // 1:1 FM, bright attack mellowing out: electric-piano tine.
  TIMBRE_PLUCK,    // Four harmonics, higher ones dying faster: nylon string.
};

struct StartupNote {
  uint16_t startMs;
  StartupTimbre timbre;
  float hz;
  uint16_t lengthMs;       // Hard end with a 15 ms release.
  uint16_t attackMs;
  uint16_t decayMs;        // Time constant of the exponential decay.
  int32_t amp;             // Peak, of 32767.
};

static const StartupNote SUNRISE_NOTES[] = {  // A major add9, rolled slowly.
  { 0, TIMBRE_EPIANO, 440.00f, 2300, 30, 900, 5200 },     // A4 (body, mostly felt in the FM partials)
  { 120, TIMBRE_EPIANO, 659.26f, 2180, 30, 800, 5200 },   // E5
  { 240, TIMBRE_EPIANO, 830.61f, 2060, 30, 750, 5200 },   // G#5
  { 360, TIMBRE_EPIANO, 987.77f, 1940, 30, 700, 5200 },   // B5
  { 520, TIMBRE_EPIANO, 1108.73f, 1780, 30, 650, 5000 },  // C#6
};
static const StartupNote STRUM_NOTES[] = {  // Gmaj9 strummed downward, one string at a time.
  { 0, TIMBRE_PLUCK, 392.00f, 2000, 1, 900, 5500 },     // G4
  { 28, TIMBRE_PLUCK, 587.33f, 1970, 1, 850, 5500 },    // D5
  { 56, TIMBRE_PLUCK, 739.99f, 1940, 1, 800, 5500 },    // F#5
  { 84, TIMBRE_PLUCK, 880.00f, 1910, 1, 750, 5500 },    // A5
  { 112, TIMBRE_PLUCK, 987.77f, 1880, 1, 700, 5500 },   // B5
  { 140, TIMBRE_PLUCK, 1174.66f, 1850, 1, 650, 5000 },  // D6
};
static const StartupNote HARP_NOTES[] = {  // G major pentatonic, up all twelve strings.
  { 0, TIMBRE_PLUCK, 293.66f, 1500, 1, 500, 4200 },     // D4
  { 55, TIMBRE_PLUCK, 392.00f, 1500, 1, 500, 4200 },    // G4
  { 110, TIMBRE_PLUCK, 440.00f, 1500, 1, 500, 4200 },   // A4
  { 165, TIMBRE_PLUCK, 493.88f, 1500, 1, 500, 4200 },   // B4
  { 220, TIMBRE_PLUCK, 587.33f, 1500, 1, 480, 4200 },   // D5
  { 275, TIMBRE_PLUCK, 659.26f, 1500, 1, 460, 4200 },   // E5
  { 330, TIMBRE_PLUCK, 783.99f, 1500, 1, 440, 4200 },   // G5
  { 385, TIMBRE_PLUCK, 880.00f, 1500, 1, 420, 4000 },   // A5
  { 440, TIMBRE_PLUCK, 987.77f, 1500, 1, 400, 3800 },   // B5
  { 495, TIMBRE_PLUCK, 1174.66f, 1500, 1, 400, 3600 },  // D6
  { 550, TIMBRE_PLUCK, 1318.51f, 1500, 1, 400, 3400 },  // E6
  { 640, TIMBRE_PLUCK, 1567.98f, 1500, 1, 700, 4200 },  // G6, held a beat
};

// Not a greeting: the soft "hello" when an app asks the product to identify
// itself (pairing, "Say hi"). Rendered like a theme, but has no light show and
// can't be picked as the power-on greeting.
constexpr uint8_t CHIME_HELLO = STARTUP_COUNT + 1;
static const StartupNote HELLO_NOTES[] = {  // G major, rolled up gently on the e-piano.
  { 0, TIMBRE_EPIANO, 783.99f, 1300, 12, 520, 4600 },    // G5
  { 110, TIMBRE_EPIANO, 987.77f, 1190, 12, 500, 4400 },  // B5
  { 220, TIMBRE_EPIANO, 1174.66f, 1080, 12, 560, 4600 }, // D6, rings a little longer
};

struct StartupScore { const StartupNote *notes; uint8_t count; };
#define STARTUP_SCORE(n) { n, sizeof(n) / sizeof(n[0]) }
static const StartupScore STARTUP_SCORES[CHIME_HELLO + 1] = {
  { nullptr, 0 }, STARTUP_SCORE(SUNRISE_NOTES), STARTUP_SCORE(STRUM_NOTES), STARTUP_SCORE(HARP_NOTES),
  STARTUP_SCORE(HELLO_NOTES),
};
#undef STARTUP_SCORE

static const int16_t STARTUP_SINE_TABLE[1024] PROGMEM = {
       0,    201,    402,    603,    804,   1005,   1206,   1407,   1608,   1809,   2009,   2210,   2410,   2611,   2811,   3012,
    3212,   3412,   3612,   3811,   4011,   4210,   4410,   4609,   4808,   5007,   5205,   5404,   5602,   5800,   5998,   6195,
    6393,   6590,   6786,   6983,   7179,   7375,   7571,   7767,   7962,   8157,   8351,   8545,   8739,   8933,   9126,   9319,
    9512,   9704,   9896,  10087,  10278,  10469,  10659,  10849,  11039,  11228,  11417,  11605,  11793,  11980,  12167,  12353,
   12539,  12725,  12910,  13094,  13279,  13462,  13645,  13828,  14010,  14191,  14372,  14553,  14732,  14912,  15090,  15269,
   15446,  15623,  15800,  15976,  16151,  16325,  16499,  16673,  16846,  17018,  17189,  17360,  17530,  17700,  17869,  18037,
   18204,  18371,  18537,  18703,  18868,  19032,  19195,  19357,  19519,  19680,  19841,  20000,  20159,  20317,  20475,  20631,
   20787,  20942,  21096,  21250,  21403,  21554,  21705,  21856,  22005,  22154,  22301,  22448,  22594,  22739,  22884,  23027,
   23170,  23311,  23452,  23592,  23731,  23870,  24007,  24143,  24279,  24413,  24547,  24680,  24811,  24942,  25072,  25201,
   25329,  25456,  25582,  25708,  25832,  25955,  26077,  26198,  26319,  26438,  26556,  26674,  26790,  26905,  27019,  27133,
   27245,  27356,  27466,  27575,  27683,  27790,  27896,  28001,  28105,  28208,  28310,  28411,  28510,  28609,  28706,  28803,
   28898,  28992,  29085,  29177,  29268,  29358,  29447,  29534,  29621,  29706,  29791,  29874,  29956,  30037,  30117,  30195,
   30273,  30349,  30424,  30498,  30571,  30643,  30714,  30783,  30852,  30919,  30985,  31050,  31113,  31176,  31237,  31297,
   31356,  31414,  31470,  31526,  31580,  31633,  31685,  31736,  31785,  31833,  31880,  31926,  31971,  32014,  32057,  32098,
   32137,  32176,  32213,  32250,  32285,  32318,  32351,  32382,  32412,  32441,  32469,  32495,  32521,  32545,  32567,  32589,
   32609,  32628,  32646,  32663,  32678,  32692,  32705,  32717,  32728,  32737,  32745,  32752,  32757,  32761,  32765,  32766,
   32767,  32766,  32765,  32761,  32757,  32752,  32745,  32737,  32728,  32717,  32705,  32692,  32678,  32663,  32646,  32628,
   32609,  32589,  32567,  32545,  32521,  32495,  32469,  32441,  32412,  32382,  32351,  32318,  32285,  32250,  32213,  32176,
   32137,  32098,  32057,  32014,  31971,  31926,  31880,  31833,  31785,  31736,  31685,  31633,  31580,  31526,  31470,  31414,
   31356,  31297,  31237,  31176,  31113,  31050,  30985,  30919,  30852,  30783,  30714,  30643,  30571,  30498,  30424,  30349,
   30273,  30195,  30117,  30037,  29956,  29874,  29791,  29706,  29621,  29534,  29447,  29358,  29268,  29177,  29085,  28992,
   28898,  28803,  28706,  28609,  28510,  28411,  28310,  28208,  28105,  28001,  27896,  27790,  27683,  27575,  27466,  27356,
   27245,  27133,  27019,  26905,  26790,  26674,  26556,  26438,  26319,  26198,  26077,  25955,  25832,  25708,  25582,  25456,
   25329,  25201,  25072,  24942,  24811,  24680,  24547,  24413,  24279,  24143,  24007,  23870,  23731,  23592,  23452,  23311,
   23170,  23027,  22884,  22739,  22594,  22448,  22301,  22154,  22005,  21856,  21705,  21554,  21403,  21250,  21096,  20942,
   20787,  20631,  20475,  20317,  20159,  20000,  19841,  19680,  19519,  19357,  19195,  19032,  18868,  18703,  18537,  18371,
   18204,  18037,  17869,  17700,  17530,  17360,  17189,  17018,  16846,  16673,  16499,  16325,  16151,  15976,  15800,  15623,
   15446,  15269,  15090,  14912,  14732,  14553,  14372,  14191,  14010,  13828,  13645,  13462,  13279,  13094,  12910,  12725,
   12539,  12353,  12167,  11980,  11793,  11605,  11417,  11228,  11039,  10849,  10659,  10469,  10278,  10087,   9896,   9704,
    9512,   9319,   9126,   8933,   8739,   8545,   8351,   8157,   7962,   7767,   7571,   7375,   7179,   6983,   6786,   6590,
    6393,   6195,   5998,   5800,   5602,   5404,   5205,   5007,   4808,   4609,   4410,   4210,   4011,   3811,   3612,   3412,
    3212,   3012,   2811,   2611,   2410,   2210,   2009,   1809,   1608,   1407,   1206,   1005,    804,    603,    402,    201,
       0,   -201,   -402,   -603,   -804,  -1005,  -1206,  -1407,  -1608,  -1809,  -2009,  -2210,  -2410,  -2611,  -2811,  -3012,
   -3212,  -3412,  -3612,  -3811,  -4011,  -4210,  -4410,  -4609,  -4808,  -5007,  -5205,  -5404,  -5602,  -5800,  -5998,  -6195,
   -6393,  -6590,  -6786,  -6983,  -7179,  -7375,  -7571,  -7767,  -7962,  -8157,  -8351,  -8545,  -8739,  -8933,  -9126,  -9319,
   -9512,  -9704,  -9896, -10087, -10278, -10469, -10659, -10849, -11039, -11228, -11417, -11605, -11793, -11980, -12167, -12353,
  -12539, -12725, -12910, -13094, -13279, -13462, -13645, -13828, -14010, -14191, -14372, -14553, -14732, -14912, -15090, -15269,
  -15446, -15623, -15800, -15976, -16151, -16325, -16499, -16673, -16846, -17018, -17189, -17360, -17530, -17700, -17869, -18037,
  -18204, -18371, -18537, -18703, -18868, -19032, -19195, -19357, -19519, -19680, -19841, -20000, -20159, -20317, -20475, -20631,
  -20787, -20942, -21096, -21250, -21403, -21554, -21705, -21856, -22005, -22154, -22301, -22448, -22594, -22739, -22884, -23027,
  -23170, -23311, -23452, -23592, -23731, -23870, -24007, -24143, -24279, -24413, -24547, -24680, -24811, -24942, -25072, -25201,
  -25329, -25456, -25582, -25708, -25832, -25955, -26077, -26198, -26319, -26438, -26556, -26674, -26790, -26905, -27019, -27133,
  -27245, -27356, -27466, -27575, -27683, -27790, -27896, -28001, -28105, -28208, -28310, -28411, -28510, -28609, -28706, -28803,
  -28898, -28992, -29085, -29177, -29268, -29358, -29447, -29534, -29621, -29706, -29791, -29874, -29956, -30037, -30117, -30195,
  -30273, -30349, -30424, -30498, -30571, -30643, -30714, -30783, -30852, -30919, -30985, -31050, -31113, -31176, -31237, -31297,
  -31356, -31414, -31470, -31526, -31580, -31633, -31685, -31736, -31785, -31833, -31880, -31926, -31971, -32014, -32057, -32098,
  -32137, -32176, -32213, -32250, -32285, -32318, -32351, -32382, -32412, -32441, -32469, -32495, -32521, -32545, -32567, -32589,
  -32609, -32628, -32646, -32663, -32678, -32692, -32705, -32717, -32728, -32737, -32745, -32752, -32757, -32761, -32765, -32766,
  -32767, -32766, -32765, -32761, -32757, -32752, -32745, -32737, -32728, -32717, -32705, -32692, -32678, -32663, -32646, -32628,
  -32609, -32589, -32567, -32545, -32521, -32495, -32469, -32441, -32412, -32382, -32351, -32318, -32285, -32250, -32213, -32176,
  -32137, -32098, -32057, -32014, -31971, -31926, -31880, -31833, -31785, -31736, -31685, -31633, -31580, -31526, -31470, -31414,
  -31356, -31297, -31237, -31176, -31113, -31050, -30985, -30919, -30852, -30783, -30714, -30643, -30571, -30498, -30424, -30349,
  -30273, -30195, -30117, -30037, -29956, -29874, -29791, -29706, -29621, -29534, -29447, -29358, -29268, -29177, -29085, -28992,
  -28898, -28803, -28706, -28609, -28510, -28411, -28310, -28208, -28105, -28001, -27896, -27790, -27683, -27575, -27466, -27356,
  -27245, -27133, -27019, -26905, -26790, -26674, -26556, -26438, -26319, -26198, -26077, -25955, -25832, -25708, -25582, -25456,
  -25329, -25201, -25072, -24942, -24811, -24680, -24547, -24413, -24279, -24143, -24007, -23870, -23731, -23592, -23452, -23311,
  -23170, -23027, -22884, -22739, -22594, -22448, -22301, -22154, -22005, -21856, -21705, -21554, -21403, -21250, -21096, -20942,
  -20787, -20631, -20475, -20317, -20159, -20000, -19841, -19680, -19519, -19357, -19195, -19032, -18868, -18703, -18537, -18371,
  -18204, -18037, -17869, -17700, -17530, -17360, -17189, -17018, -16846, -16673, -16499, -16325, -16151, -15976, -15800, -15623,
  -15446, -15269, -15090, -14912, -14732, -14553, -14372, -14191, -14010, -13828, -13645, -13462, -13279, -13094, -12910, -12725,
  -12539, -12353, -12167, -11980, -11793, -11605, -11417, -11228, -11039, -10849, -10659, -10469, -10278, -10087,  -9896,  -9704,
   -9512,  -9319,  -9126,  -8933,  -8739,  -8545,  -8351,  -8157,  -7962,  -7767,  -7571,  -7375,  -7179,  -6983,  -6786,  -6590,
   -6393,  -6195,  -5998,  -5800,  -5602,  -5404,  -5205,  -5007,  -4808,  -4609,  -4410,  -4210,  -4011,  -3811,  -3612,  -3412,
   -3212,  -3012,  -2811,  -2611,  -2410,  -2210,  -2009,  -1809,  -1608,  -1407,  -1206,  -1005,   -804,   -603,   -402,   -201,
};

inline const int16_t *startupSine() {  // 1024 entries in flash, index = phase >> 22.
  return STARTUP_SINE_TABLE;
}

inline int32_t startupDecayQ30(float ms) {  // Per-sample multiplier for time constant `ms`.
  return (int32_t)(expf(-1000.0f / (ms * STARTUP_RATE)) * (1 << 30));
}

constexpr uint8_t STARTUP_MAX_NOTES = 12;

// Calls emit(int32_t sample) for every sample; stops early when stop() is true
// (checked every 64 samples). Samples stay within ±32767.
template <typename Emit, typename Stop>
void renderStartupNotes(const StartupNote *notes, uint8_t noteCount, Emit emit, Stop stop) {
  if (!notes || !noteCount) return;
  const int16_t *sine = startupSine();
  const uint8_t count = noteCount < STARTUP_MAX_NOTES ? noteCount : STARTUP_MAX_NOTES;

  struct Voice {
    uint32_t start, length, attack, release;
    uint32_t phase, step, phase2, step2;  // phase2: FM modulator / bar partial / harmonics base
    int32_t env, decay;                    // Q30
    int32_t env2, decay2;                  // Q30, brightness (FM index, partials)
  } voices[STARTUP_MAX_NOTES] = {};

  uint32_t total = 0;
  for (uint8_t i = 0; i < count; i++) {
    const StartupNote &note = notes[i];
    Voice &v = voices[i];
    v.start = (uint32_t)note.startMs * STARTUP_RATE / 1000;
    v.length = (uint32_t)note.lengthMs * STARTUP_RATE / 1000;
    v.attack = (uint32_t)note.attackMs * STARTUP_RATE / 1000 + 1;
    v.release = STARTUP_RATE * 15 / 1000;
    v.step = (uint32_t)(note.hz * (4294967296.0f / STARTUP_RATE));
    v.env = v.env2 = 1 << 30;
    v.decay = startupDecayQ30(note.decayMs);
    switch (note.timbre) {
      case TIMBRE_EPIANO: v.step2 = v.step; v.decay2 = startupDecayQ30(note.decayMs / 5.0f); break;
      case TIMBRE_PLUCK: v.decay2 = startupDecayQ30(note.decayMs / 2.5f); break;
    }
    if (v.start + v.length > total) total = v.start + v.length;
  }

  for (uint32_t n = 0; n < total; n++) {
    if ((n & 63) == 0 && stop()) return;
    int32_t mixed = 0;
    for (uint8_t i = 0; i < count; i++) {
      Voice &v = voices[i];
      if (n < v.start || n >= v.start + v.length) continue;
      const uint32_t age = n - v.start, left = v.start + v.length - n;
      int32_t s;
      switch (notes[i].timbre) {
        case TIMBRE_EPIANO: {
          // Index 1.6 rad at the strike, fading to a near-pure sine.
          const int32_t index = (int32_t)((int64_t)v.env2 * 260 >> 30);  // x sine x 128 = 1.6 rad peak
          const uint32_t offset = (uint32_t)((int64_t)sine[v.phase2 >> 22] * index << 7);
          s = sine[(v.phase + offset) >> 22];
          v.phase2 += v.step2;
          v.env2 = (int64_t)v.env2 * v.decay2 >> 30;
          break;
        }
        case TIMBRE_PLUCK: {
          // Harmonics 1-4 at 1, 1/2, 1/3, 1/4, the upper three fading with env2.
          const int32_t bright = v.env2 >> 15;  // 0..32768
          const int32_t upper = sine[(v.phase * 2) >> 22] / 2 + sine[(v.phase * 3) >> 22] / 3 +
                                sine[(v.phase * 4) >> 22] / 4;
          s = (sine[v.phase >> 22] + (int32_t)((int64_t)upper * bright >> 15)) * 2 / 3;
          v.env2 = (int64_t)v.env2 * v.decay2 >> 30;
          break;
        }
        default: s = 0; break;
      }
      v.phase += v.step;
      int32_t gain = (int32_t)((int64_t)notes[i].amp * (v.env >> 15) >> 15);
      if (age < v.attack) gain = (int32_t)((int64_t)gain * age / v.attack);
      if (left < v.release) gain = (int32_t)((int64_t)gain * left / v.release);
      mixed += (int32_t)((int64_t)s * gain >> 15);
      v.env = (int64_t)v.env * v.decay >> 30;
    }
    emit(mixed > 32767 ? 32767 : mixed < -32767 ? -32767 : mixed);
  }
}

template <typename Emit, typename Stop>
void renderStartupSound(uint8_t theme, Emit emit, Stop stop) {
  if (theme == STARTUP_OFF || theme > CHIME_HELLO) return;
  const StartupScore &score = STARTUP_SCORES[theme];
  renderStartupNotes(score.notes, score.count, emit, stop);
}

// ---- Multi-rack synchronized greet wave ------------------------------------
// Continuous rising G-major pentatonic arpeggio + aurora comet across 1..8
// racks, culminating in a synchronized spatial Gmaj9 chord bloom on all racks.

constexpr uint16_t GREET_SWEEP_MS = 480;   // 12 LEDs x 40 ms per rack
constexpr uint16_t GREET_FINALE_MS = 950;  // Unified chord & shimmer tail

static const float GREET_SCALE_HZ[20] = {
  293.66f, 329.63f, 392.00f, 440.00f, 493.88f,     // D4 E4 G4 A4 B4
  587.33f, 659.26f, 783.99f, 880.00f, 987.77f,     // D5 E5 G5 A5 B5
  1174.66f, 1318.51f, 1567.98f, 1760.00f, 1975.53f, // D6 E6 G6 A6 B6
  2349.32f, 2637.02f, 3135.96f, 3520.00f, 3951.07f  // D7 E7 G7 A7 B7
};

// Spatial Gmaj9 finale voices per rack (root/5th, 3rd/9th, high octave/shimmer).
static const float GREET_FINALE_HZ[3][2] = {
  { 392.00f, 587.33f },    // G4 + D5
  { 880.00f, 987.77f },    // A5 + B5
  { 1567.98f, 2349.32f },  // G6 + D7
};

inline uint32_t greetTotalMs(uint8_t count) {
  const uint8_t c = count < 1 ? 1 : count > 8 ? 8 : count;
  return (uint32_t)c * GREET_SWEEP_MS + GREET_FINALE_MS;
}

template <typename Emit, typename Stop>
void renderGreetSound(uint8_t index, uint8_t count, uint16_t delayMs, Emit emit, Stop stop) {
  const uint8_t c = count < 1 ? 1 : count > 8 ? 8 : count;
  const uint8_t idx = index < c ? index : (c - 1);
  StartupNote notes[STARTUP_MAX_NOTES];
  uint8_t n = 0;

  if (c == 1) {
    // Single rack: lush 10-note rising harp sweep + warm resolving chord.
    for (uint8_t k = 0; k < 10; k++) {
      notes[n++] = { (uint16_t)(delayMs + k * 46), TIMBRE_PLUCK, GREET_SCALE_HZ[k],
                     900, 2, 420, 4200 };
    }
    const uint16_t fin = delayMs + GREET_SWEEP_MS;
    notes[n++] = { fin, TIMBRE_EPIANO, 783.99f, 950, 14, 520, 4600 };   // G5
    notes[n++] = { fin, TIMBRE_EPIANO, 1174.66f, 950, 14, 560, 4400 };  // D6
  } else {
    // Multi-rack: 6 continuous ascending notes per rack + spatial finale chord.
    const uint8_t base = (idx * 5) <= 13 ? (idx * 5) : 13;
    for (uint8_t k = 0; k < 6; k++) {
      const uint16_t amp = (uint16_t)(4400 - k * 140);
      notes[n++] = { (uint16_t)(delayMs + k * 80), TIMBRE_PLUCK, GREET_SCALE_HZ[base + k],
                     1050, 2, 480, amp };
    }
    const uint16_t fin = (uint16_t)c * GREET_SWEEP_MS;
    const uint8_t voiceRow = idx % 3;
    notes[n++] = { fin, TIMBRE_EPIANO, GREET_FINALE_HZ[voiceRow][0], 950, 16, 520, 4600 };
    notes[n++] = { fin, TIMBRE_EPIANO, GREET_FINALE_HZ[voiceRow][1], 950, 16, 560, 4200 };
  }

  renderStartupNotes(notes, n, emit, stop);
}

// ---- Lights -----------------------------------------------------------------

struct StartupRgbw { uint8_t r, g, b, w; };

inline float startupClamp01(float x) { return x < 0 ? 0 : x > 1 ? 1 : x; }
inline float startupSmooth(float x) { x = startupClamp01(x); return x * x * (3 - 2 * x); }
inline float startupDecay(float ageMs, float tauMs) { return ageMs < 0 ? 0 : expf(-ageMs / tauMs); }
inline void startupAdd(StartupRgbw &p, float level, float r, float g, float b, float w) {
  level = startupClamp01(level);
  level *= level;  // Perceptual: LEDs look far brighter than their duty cycle.
  auto add = [level](uint8_t &c, float v) { const float x = c + v * level; c = x > 255 ? 255 : (uint8_t)x; };
  add(p.r, r); add(p.g, g); add(p.b, b); add(p.w, w);
}

// Hue 0..1 to a saturated RGB at full scale.
inline void startupHue(float h, float &r, float &g, float &b) {
  h -= floorf(h);
  const float x = h * 6;
  r = 255 * startupClamp01(fabsf(x - 3) - 1);
  g = 255 * startupClamp01(2 - fabsf(x - 2));
  b = 255 * startupClamp01(2 - fabsf(x - 4));
}

// Fills out[STARTUP_LEDS] for time ms since the greeting started.
inline void renderStartupLights(uint8_t theme, uint32_t ms, StartupRgbw out[STARTUP_LEDS]) {
  for (uint8_t i = 0; i < STARTUP_LEDS; i++) out[i] = { 0, 0, 0, 0 };
  if (theme == STARTUP_OFF || theme > STARTUP_COUNT) return;
  const float t = (float)ms;
  const float end = STARTUP_MS[theme];
  const float outro = 1 - startupSmooth((t - (end - 500)) / 500);  // Everything fades the last 0.5 s.

  switch (theme) {
    case 1: {  // Sunrise: night sky, then the sun climbs out of the middle.
      // The sun's disc grows from a dim red ember at the centre through orange and
      // gold to warm white, while the sky at the ends goes night blue -> violet ->
      // rose -> peach. One "sun height" drives both.
      const float h = startupSmooth(t / 2300);
      const float radius = 0.06f + 0.62f * h;  // In half-rack units: 0 centre .. 1 ends.
      // Sun colour along h: deep red, orange, gold, then the white die joins.
      const float sunR = 255, sunG = 15 + 175 * startupClamp01(h * 1.3f), sunB = 25 * startupClamp01(h * 2 - 1);
      const float sunW = 230 * startupClamp01(h * 2.2f - 1.2f);
      // Sky colour along h.
      const float skyR = 10 + 170 * startupClamp01(h * 1.6f - 0.2f);
      const float skyG = 4 + 70 * startupClamp01(h * 2 - 0.9f);
      const float skyB = 160 - 110 * startupClamp01(h * 1.5f - 0.4f);
      const float skyLevel = (0.4f + 0.3f * h) * startupSmooth(t / 400);
      for (uint8_t i = 0; i < STARTUP_LEDS; i++) {
        const float d = fabsf(i - 5.5f) / 5.5f;
        const float disc = startupSmooth((radius - d) / 0.25f + 0.5f);  // Soft edge.
        const float sun = disc * (0.25f + 0.75f * h);
        startupAdd(out[i], (1 - disc) * skyLevel * outro, skyR, skyG, skyB, 0);
        startupAdd(out[i], sun * outro, sunR, sunG, sunB, sunW);
      }
      break;
    }
    case 2: {  // Strum: a sweep across the rack, each string a band of green to blue, ringing out.
      for (uint8_t i = 0; i < STARTUP_LEDS; i++) {
        const float hit = i * 14.0f;  // The 6 strings span 140 ms across 12 LEDs.
        const float age = t - hit;
        if (age < 0) continue;
        float r, g, b;
        startupHue(0.30f + i * 0.035f, r, g, b);  // green through teal to blue
        const float level = (0.6f + 0.4f * startupDecay(age, 180)) * startupSmooth(age / 25) *
                            startupDecay(age, 3000) * outro;
        startupAdd(out[i], level, r, g, b, 60 * startupDecay(age, 90));
      }
      break;
    }
    case 3: {  // Harp: each LED is a string; it flashes when its note plays, then glows on.
      for (uint8_t i = 0; i < STARTUP_LEDS; i++) {
        const float age = t - HARP_NOTES[i].startMs;
        if (age < 0) continue;
        float r, g, b;
        startupHue(0.83f + i * 0.022f, r, g, b);  // magenta through rose to amber
        const float level = (0.45f + 0.55f * startupDecay(age, 250)) * startupSmooth(age / 15) * outro;
        startupAdd(out[i], level, r, g, b, 200 * startupDecay(age, 80));
      }
      break;
    }
  }
}

// Multi-rack aurora comet + unified finale bloom across 1..8 racks.
inline void renderGreetLights(uint8_t index, uint8_t count, uint16_t delayMs,
                              uint32_t elapsedMs, StartupRgbw out[STARTUP_LEDS]) {
  for (uint8_t i = 0; i < STARTUP_LEDS; i++) out[i] = { 0, 0, 0, 0 };
  const uint8_t c = count < 1 ? 1 : count > 8 ? 8 : count;
  const uint8_t idx = index < c ? index : (c - 1);
  const float t = (float)elapsedMs;
  const float finaleAt = (float)c * GREET_SWEEP_MS;
  const float endAt = finaleAt + GREET_FINALE_MS;
  if (t > endAt) return;
  const float outro = 1.0f - startupSmooth((t - (endAt - 450.0f)) / 450.0f);

  const float stepMs = (float)GREET_SWEEP_MS / STARTUP_LEDS;
  const float totalLeds = (float)c * STARTUP_LEDS;
  const float bloomAge = t - finaleAt;
  const float bloom = bloomAge >= 0
      ? startupSmooth(bloomAge / 55.0f) * startupDecay(bloomAge, 420.0f)
      : 0.0f;

  for (uint8_t i = 0; i < STARTUP_LEDS; i++) {
    const float globalPos = ((float)idx * STARTUP_LEDS + i) / totalLeds;
    float r, g, b;
    startupHue(0.50f + globalPos * 0.45f, r, g, b);  // cyan -> emerald -> gold -> rose
    const float age = t - ((float)delayMs + i * stepMs);
    float level = 0.0f;
    float white = 0.0f;
    if (age >= 0) {
      const float hit = startupSmooth(age / 18.0f);
      const float tail = 0.30f + 0.70f * startupDecay(age, 320.0f);
      level = hit * tail * outro;
      white = 220.0f * startupDecay(age, 75.0f) * outro;
    }
    if (bloom > 0.0f) {
      const float bLevel = bloom * 0.95f;
      if (bLevel > level) level = bLevel;
      const float bWhite = 200.0f * bloom * startupDecay(bloomAge, 160.0f);
      if (bWhite > white) white = bWhite;
    }
    if (level > 0.0f || white > 0.0f) {
      startupAdd(out[i], level, r, g, b, white);
    }
  }
}
