#pragma once

#include <cstdint>
#include <vector>

struct SoundBuffer {
  std::vector<float> samples;
  std::uint32_t sampleRate = 48000;
  std::uint32_t channels = 2;
};

inline constexpr float kUiSoundGamma = 2.2F;
