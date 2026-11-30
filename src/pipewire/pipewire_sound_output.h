#pragma once

#include "pipewire/sound_buffer.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <pipewire/pipewire.h>
#include <string>
#include <vector>

struct pw_stream;
struct spa_source;

class PipeWireSoundOutputImpl {
public:
  PipeWireSoundOutputImpl();
  ~PipeWireSoundOutputImpl();

  PipeWireSoundOutputImpl(const PipeWireSoundOutputImpl&) = delete;
  PipeWireSoundOutputImpl& operator=(const PipeWireSoundOutputImpl&) = delete;

  void play(const std::string& name, const std::shared_ptr<const SoundBuffer>& buffer, float volume);
  void setVolume(float volume);

  static void onProcess(void* userdata);
  static void onStreamStateChanged(void* userdata, pw_stream_state oldState, pw_stream_state state, const char* error);
  static void onDrained(void* userdata);
  static void onStreamCloseTimer(void* userdata, std::uint64_t expirations);
  static void onStartTimeoutTimer(void* userdata, std::uint64_t expirations);

private:
  struct ActiveStream {
    PipeWireSoundOutputImpl* owner = nullptr;
    pw_stream* stream = nullptr;
    std::string name;
    std::shared_ptr<const SoundBuffer> buffer;
    std::chrono::steady_clock::time_point createdAt;
    std::size_t cursor = 0;
    bool started = false;
    bool draining = false;
    bool finished = false;
  };

  void processStream(ActiveStream& streamState);
  void markFinished(ActiveStream& streamState);
  void removeFinished();
  void expireUnstarted();
  void armStartTimeout();

  pw_thread_loop* m_threadLoop = nullptr;
  pw_loop* m_loop = nullptr;
  spa_source* m_streamCloseTimer = nullptr;
  spa_source* m_startTimeoutTimer = nullptr;
  float m_volume = 1.0F;
  std::vector<std::unique_ptr<ActiveStream>> m_active;
};
