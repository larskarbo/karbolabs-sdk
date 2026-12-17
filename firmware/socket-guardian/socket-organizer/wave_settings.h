#pragma once
#include <stdint.h>

// All times are measured from celebration start, except durations and blendMs
// (measured from wave start). Keep this POD layout stable for Preferences v1.
struct WaveSettings {
  uint32_t waveStartMs = 1000;
  uint32_t waveMs = 5000;
  uint32_t blendMs = 3000;
  uint32_t fadeStartMs = 1000;
  uint32_t fadeMs = 6000;
  uint32_t soundMs = 5000;
  uint32_t feather256 = 512;
  uint32_t soundLevel = 8000;
  uint32_t soundHz = 660;
  uint32_t soundRiseHz = 660;
  uint32_t debugMarkers = 0;
};

inline bool validWaveSettings(const WaveSettings &s) {
  return s.waveStartMs >= 520 && s.waveStartMs <= 10000 &&
      s.waveMs >= 500 && s.waveMs <= 20000 && s.blendMs < s.waveMs &&
      s.fadeStartMs <= 30000 && s.fadeMs >= 500 && s.fadeMs <= 30000 &&
      s.fadeStartMs + s.fadeMs >= s.waveStartMs + s.waveMs &&
      s.soundMs >= 500 && s.soundMs <= 30000 &&
      s.feather256 >= 128 && s.feather256 <= 1536 &&
      s.soundLevel <= 8000 && s.soundHz >= 200 && s.soundHz <= 3000 &&
      s.soundRiseHz <= 3000 && s.debugMarkers <= 1;
}

inline uint32_t waveFadeEnd(const WaveSettings &s) { return s.fadeStartMs + s.fadeMs; }
inline uint32_t waveTotalMs(const WaveSettings &s) {
  const uint32_t lightEnd = waveFadeEnd(s) + (s.debugMarkers ? 180 : 0);
  return lightEnd > s.soundMs ? lightEnd : s.soundMs;
}
inline uint8_t waveOpacity(const WaveSettings &s, uint32_t elapsed) {
  if (elapsed < s.fadeStartMs) return 255;
  if (elapsed >= waveFadeEnd(s)) return 0;
  return 255 - (elapsed - s.fadeStartMs) * 255 / s.fadeMs;
}

inline uint8_t waveReveal(uint32_t radius256, uint32_t distance256, uint32_t feather256) {
  if (!distance256) return 255;
  // Signed division matters: an unreached LED has a negative numerator.
  const int32_t reveal = ((int32_t)radius256 - (int32_t)distance256) * 255 / (int32_t)feather256;
  return reveal < 0 ? 0 : reveal > 255 ? 255 : reveal;
}
