#pragma once

#include "pipewire/sound_buffer.h"

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace freebsd_oss {

  [[nodiscard]] std::vector<std::int16_t> convertFloatToS16Le(std::span<const float> samples, float gain);

} // namespace freebsd_oss

struct FreebsdOssDspOps {
  std::function<bool(std::span<const std::int16_t> pcm, std::uint32_t sampleRate, std::uint32_t channels)> playPcm;
};

/// Native FreeBSD OSS event-sound playback backend writing S16_LE PCM to /dev/dsp.
class FreebsdOssSoundOutputImpl {
public:
  explicit FreebsdOssSoundOutputImpl(FreebsdOssDspOps ops = defaultOps());
  ~FreebsdOssSoundOutputImpl();

  FreebsdOssSoundOutputImpl(const FreebsdOssSoundOutputImpl&) = delete;
  FreebsdOssSoundOutputImpl& operator=(const FreebsdOssSoundOutputImpl&) = delete;
  FreebsdOssSoundOutputImpl(FreebsdOssSoundOutputImpl&&) = delete;
  FreebsdOssSoundOutputImpl& operator=(FreebsdOssSoundOutputImpl&&) = delete;

  void play(const std::string& name, const std::shared_ptr<const SoundBuffer>& buffer, float volume);
  void setVolume(float volume);

  static FreebsdOssDspOps defaultOps();

private:
  struct PendingSound {
    std::string name;
    std::shared_ptr<const SoundBuffer> buffer;
  };

  void workerLoop();

  FreebsdOssDspOps m_ops;
  std::mutex m_mutex;
  std::condition_variable m_cv;
  std::deque<PendingSound> m_queue;
  float m_volume = 1.0F;
  bool m_stopping = false;
  std::thread m_worker;
};
