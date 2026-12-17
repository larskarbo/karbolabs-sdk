#pragma once
#include <math.h>
#include <stdint.h>

// How a missing socket's LED nags. Edited live from the /pulse web page and
// saved as one POD blob (Preferences "pulse"/"v1"); keep the layout stable.
enum PulseStyle : uint32_t {
  PULSE_BREATHE,    // Smooth rise and fall.
  PULSE_BLINK,      // Hard on/off (the original behaviour).
  PULSE_HEARTBEAT,  // Two soft thumps, then rest.
  PULSE_SOLID,      // Constant glow.
  PULSE_OFF,        // Missing sockets stay dark.
  PULSE_STYLE_COUNT
};

enum PulseCurve : uint32_t {
  CURVE_SINE,      // Symmetric cosine.
  CURVE_BREATH,    // exp(sin): lingers dark, quick soft swell, like breathing.
  CURVE_TRIANGLE,  // Linear up/down.
  CURVE_COUNT
};

struct PulseSettings {
  uint32_t style = PULSE_BLINK;
  uint32_t curve = CURVE_SINE;
  uint32_t periodMs = 600;   // One full pulse cycle.
  uint32_t peak = 55;         // Brightness at the top of the pulse, 0-255.
  uint32_t floor = 0;         // Brightness at the bottom of the pulse, 0-255.
  uint32_t gamma = 1;         // 1 = perceptual swing: the glow eases out of the dark.
  uint32_t color = 0xFF0000;  // RGB at full brightness, scaled by the pulse.
  uint32_t white = 0;         // Extra white channel at full brightness.
  uint32_t dutyPercent = 50;  // Blink only: share of each cycle that is lit.
  uint32_t delayMs = 0;    // Stay dark this long after a socket is lifted.
  uint32_t fadeInMs = 0;   // Then ramp the pulse in over this long.
  uint32_t spreadMs = 0;      // Per-position phase lag, 0 = all LEDs in sync.
  uint32_t approachGlow = 1;  // Warm-white preview while a socket is being returned.
};
constexpr uint8_t PULSE_FIELD_COUNT = 13;

// Why a pulse is invalid, as an app-facing message, or nullptr when it's fine.
inline const char *pulseSettingsError(const PulseSettings &s) {
  if (s.style >= PULSE_STYLE_COUNT) return "pulse.style must be 0-4";
  if (s.curve >= CURVE_COUNT) return "pulse.curve must be 0-2";
  if (s.periodMs < 200 || s.periodMs > 20000) return "pulse.periodMs must be 200-20000";
  if (s.peak > 255) return "pulse.peak must be 0-255";
  if (s.floor > s.peak) return "pulse.floor must not exceed pulse.peak";
  if (s.gamma > 1) return "pulse.gamma must be 0 or 1";
  if (s.color > 0xFFFFFF) return "pulse.color must be 0-0xFFFFFF";
  if (s.white > 255) return "pulse.white must be 0-255";
  if (s.dutyPercent < 1 || s.dutyPercent > 99) return "pulse.dutyPercent must be 1-99";
  if (s.delayMs > 60000) return "pulse.delayMs must be 0-60000";
  if (s.fadeInMs > 20000) return "pulse.fadeInMs must be 0-20000";
  if (s.spreadMs > 5000) return "pulse.spreadMs must be 0-5000";
  if (s.approachGlow > 1) return "pulse.approachGlow must be 0 or 1";
  return nullptr;
}

inline bool validPulseSettings(const PulseSettings &s) { return !pulseSettingsError(s); }

// Shape of one cycle at phase 0..1, returns 0..1. Every shape starts at 0.
inline float pulseWave(const PulseSettings &s, float phase) {
  constexpr float TWO_PI_F = 6.2831853f;
  switch (s.style) {
    case PULSE_BLINK: return phase < s.dutyPercent / 100.0f ? 1.0f : 0.0f;
    case PULSE_SOLID: return 1.0f;
    case PULSE_OFF: return 0.0f;
    case PULSE_HEARTBEAT: {
      // Two raised-cosine bumps (strong, then softer) in the first ~45 %.
      auto bump = [](float x, float start, float width) {
        if (x < start || x >= start + width) return 0.0f;
        return 0.5f - 0.5f * cosf(6.2831853f * (x - start) / width);
      };
      const float a = bump(phase, 0.0f, 0.18f);
      const float b = 0.7f * bump(phase, 0.2f, 0.25f);
      return a > b ? a : b;
    }
    default: break;
  }
  if (s.curve == CURVE_TRIANGLE) return phase < 0.5f ? phase * 2 : 2 - phase * 2;
  if (s.curve == CURVE_BREATH) {
    // (e^sin(x) - 1/e) / (e - 1/e), phase-shifted to start at its minimum.
    const float v = expf(sinf(TWO_PI_F * phase - 1.5707963f));
    return (v - 0.36787944f) / (2.7182818f - 0.36787944f);
  }
  return 0.5f - 0.5f * cosf(TWO_PI_F * phase);
}

// 0..255 floating-point brightness for a missing socket at `physical` position,
// `nowMs` on the shared clock (keeps several missing sockets in step) and
// `missingMs` since it was lifted (drives the delay and fade-in).
inline float pulseLevelFloat(const PulseSettings &s, uint32_t nowMs, uint32_t missingMs,
                             uint8_t physical) {
  if (s.style == PULSE_OFF || missingMs < s.delayMs) return 0.0f;
  const uint32_t lag = s.spreadMs * physical;
  const float phase = (float)((nowMs + s.periodMs - lag % s.periodMs) % s.periodMs) /
                      s.periodMs;
  float w = pulseWave(s, phase);
  if (w < 0) w = 0;
  if (w > 1) w = 1;
  // Gamma shapes only the swing, so `peak` and `floor` stay literal LED values.
  if (s.gamma) w = powf(w, 2.2f);
  float level = s.floor + (float)(s.peak - s.floor) * w;  // 0..255
  const uint32_t intoFade = missingMs - s.delayMs;
  if (intoFade < s.fadeInMs) level *= (float)intoFade / s.fadeInMs;
  return level > 255.0f ? 255.0f : (level < 0.0f ? 0.0f : level);
}

inline uint8_t pulseLevel(const PulseSettings &s, uint32_t nowMs, uint32_t missingMs,
                          uint8_t physical) {
  const int rounded = (int)(pulseLevelFloat(s, nowMs, missingMs, physical) + 0.5f);
  return rounded > 255 ? 255 : rounded;
}
