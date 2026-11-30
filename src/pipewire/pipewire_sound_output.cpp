#include "pipewire/pipewire_sound_output.h"

#include "core/log.h"
#include "pipewire/pipewire_context.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>
#include <pipewire/pipewire.h>
#include <spa/param/audio/raw-utils.h>
#include <spa/param/param.h>
#include <spa/pod/builder.h>
#include <spa/utils/result.h>
#include <utility>

namespace {

  constexpr Logger kLog("sound");
  // A stream that WirePlumber never links to a sink gets no callbacks at all; give up on it after this long.
  constexpr auto kStreamStartTimeout = std::chrono::seconds(5);

  class ThreadLoopLock {
  public:
    explicit ThreadLoopLock(pw_thread_loop* loop) : m_loop(loop) { pw_thread_loop_lock(m_loop); }
    ~ThreadLoopLock() { pw_thread_loop_unlock(m_loop); }
    ThreadLoopLock(const ThreadLoopLock&) = delete;
    ThreadLoopLock& operator=(const ThreadLoopLock&) = delete;

  private:
    pw_thread_loop* m_loop;
  };

  const pw_stream_events kStreamEvents = [] {
    pw_stream_events events{};
    events.version = PW_VERSION_STREAM_EVENTS;
    events.state_changed = PipeWireSoundOutputImpl::onStreamStateChanged;
    events.drained = PipeWireSoundOutputImpl::onDrained;
    events.process = PipeWireSoundOutputImpl::onProcess;
    return events;
  }();

} // namespace

PipeWireSoundOutputImpl::PipeWireSoundOutputImpl() {
  m_threadLoop = pw_thread_loop_new("noctalia-sound", nullptr);
  if (m_threadLoop == nullptr) {
    kLog.warn("failed to create sound playback loop");
    return;
  }
  m_loop = pw_thread_loop_get_loop(m_threadLoop);
  m_streamCloseTimer = pw_loop_add_timer(m_loop, onStreamCloseTimer, this);
  m_startTimeoutTimer = pw_loop_add_timer(m_loop, onStartTimeoutTimer, this);
  if (m_streamCloseTimer == nullptr || m_startTimeoutTimer == nullptr || pw_thread_loop_start(m_threadLoop) < 0) {
    kLog.warn("failed to start sound playback loop");
    pw_thread_loop_destroy(m_threadLoop);
    m_threadLoop = nullptr;
    m_loop = nullptr;
    m_streamCloseTimer = nullptr;
    m_startTimeoutTimer = nullptr;
  }
}

PipeWireSoundOutputImpl::~PipeWireSoundOutputImpl() {
  if (m_threadLoop != nullptr) {
    pw_thread_loop_stop(m_threadLoop);
  }
  if (m_streamCloseTimer != nullptr) {
    pw_loop_destroy_source(m_loop, m_streamCloseTimer);
    m_streamCloseTimer = nullptr;
  }
  if (m_startTimeoutTimer != nullptr) {
    pw_loop_destroy_source(m_loop, m_startTimeoutTimer);
    m_startTimeoutTimer = nullptr;
  }
  for (auto& active : m_active) {
    if (active->stream != nullptr) {
      pw_stream_disconnect(active->stream);
      pw_stream_destroy(active->stream);
      active->stream = nullptr;
    }
  }
  m_active.clear();
  if (m_threadLoop != nullptr) {
    pw_thread_loop_destroy(m_threadLoop);
  }
}

void PipeWireSoundOutputImpl::play(
    const std::string& name, const std::shared_ptr<const SoundBuffer>& buffer, float volume
) {
  if (m_loop == nullptr || buffer == nullptr || buffer->samples.empty()) {
    return;
  }

  const float clampedVolume = std::clamp(volume, 0.0F, 1.0F);
  if (clampedVolume <= 0.0F) {
    return;
  }

  // Audio callbacks and stream cleanup run independently of the shell's UI loop.
  const ThreadLoopLock lock(m_threadLoop);
  m_volume = clampedVolume;
  removeFinished();

  for (const auto& active : m_active) {
    if (!active->finished && active->buffer.get() == buffer.get()) {
      return;
    }
  }

  auto active = std::make_unique<ActiveStream>();
  active->owner = this;
  active->name = name;
  active->buffer = buffer;
  active->createdAt = std::chrono::steady_clock::now();

  // pw_stream_new_simple() creates a private context from a copy of these properties.
  pw_properties* props = pw_properties_new(
      PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Playback", PW_KEY_MEDIA_ROLE, "Notification", PW_KEY_APP_NAME,
      "Noctalia", noctalia::pipewire::kContextRtModuleKey, noctalia::pipewire::kContextRtModuleDisabled, nullptr
  );
  active->stream = pw_stream_new_simple(m_loop, "noctalia-sound", props, &kStreamEvents, active.get());
  if (active->stream == nullptr) {
    kLog.warn("failed to create stream for sound \"{}\"", name);
    return;
  }

  std::uint8_t formatBuffer[1024];
  spa_pod_builder builder{};
  spa_pod_builder_init(&builder, formatBuffer, sizeof(formatBuffer));
  spa_audio_info_raw audioInfo{};
  audioInfo.format = SPA_AUDIO_FORMAT_F32;
  audioInfo.rate = buffer->sampleRate;
  audioInfo.channels = buffer->channels;
  const spa_pod* params[1];
  params[0] = reinterpret_cast<spa_pod*>(spa_format_audio_raw_build(&builder, SPA_PARAM_EnumFormat, &audioInfo));

  const int rc = pw_stream_connect(
      active->stream, PW_DIRECTION_OUTPUT, PW_ID_ANY,
      static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS), params, 1
  );
  if (rc < 0) {
    kLog.warn("failed to connect stream for sound \"{}\": {}", name, spa_strerror(rc));
    pw_stream_destroy(active->stream);
    return;
  }

  kLog.debug("sound \"{}\": stream created (media.role=Notification)", name);
  m_active.push_back(std::move(active));
  armStartTimeout();
}

void PipeWireSoundOutputImpl::setVolume(float volume) {
  const float clamped = std::clamp(volume, 0.0F, 1.0F);
  if (m_threadLoop == nullptr) {
    m_volume = clamped;
    return;
  }
  const ThreadLoopLock lock(m_threadLoop);
  m_volume = clamped;
}

void PipeWireSoundOutputImpl::onProcess(void* userdata) {
  auto* streamState = static_cast<ActiveStream*>(userdata);
  if (streamState == nullptr || streamState->owner == nullptr) {
    return;
  }
  streamState->owner->processStream(*streamState);
}

void PipeWireSoundOutputImpl::onStreamStateChanged(
    void* userdata, pw_stream_state oldState, pw_stream_state state, const char* error
) {
  auto* streamState = static_cast<ActiveStream*>(userdata);
  if (streamState == nullptr || streamState->owner == nullptr) {
    return;
  }

  kLog.debug(
      "sound \"{}\": {} -> {} (node {})", streamState->name, pw_stream_state_as_string(oldState),
      pw_stream_state_as_string(state), pw_stream_get_node_id(streamState->stream)
  );
  if (state == PW_STREAM_STATE_STREAMING) {
    streamState->started = true;
  }
  if (state == PW_STREAM_STATE_ERROR) {
    kLog.warn("sound stream error: {}", error != nullptr ? error : "unknown");
    streamState->owner->markFinished(*streamState);
  }
  if (state == PW_STREAM_STATE_UNCONNECTED) {
    streamState->owner->markFinished(*streamState);
  }
}

void PipeWireSoundOutputImpl::onDrained(void* userdata) {
  auto* streamState = static_cast<ActiveStream*>(userdata);
  if (streamState == nullptr || streamState->owner == nullptr) {
    return;
  }
  streamState->owner->markFinished(*streamState);
}

void PipeWireSoundOutputImpl::processStream(ActiveStream& streamState) {
  if (streamState.stream == nullptr || streamState.buffer == nullptr || streamState.finished) {
    markFinished(streamState);
    return;
  }

  pw_buffer* pwBuffer = pw_stream_dequeue_buffer(streamState.stream);
  if (pwBuffer == nullptr) {
    return;
  }

  spa_buffer* spaBuffer = pwBuffer->buffer;
  spa_data& data = spaBuffer->datas[0];
  if (data.data == nullptr || data.maxsize < sizeof(float)) {
    pw_stream_queue_buffer(streamState.stream, pwBuffer);
    return;
  }

  const auto* src = streamState.buffer->samples.data();
  const std::size_t sampleCount = streamState.buffer->samples.size();
  auto* dst = static_cast<float*>(data.data);
  const std::size_t capacitySamples = data.maxsize / sizeof(float);
  const std::size_t remaining =
      (streamState.cursor < sampleCount && !streamState.draining) ? (sampleCount - streamState.cursor) : 0;
  const std::size_t copySamples = std::min(capacitySamples, remaining);
  const float playbackGain = std::pow(m_volume, kUiSoundGamma);

  for (std::size_t i = 0; i < copySamples; ++i) {
    dst[i] = src[streamState.cursor + i] * playbackGain;
  }

  if (copySamples < capacitySamples) {
    std::memset(dst + copySamples, 0, (capacitySamples - copySamples) * sizeof(float));
  }

  streamState.cursor += copySamples;
  data.chunk->offset = 0;
  data.chunk->size = static_cast<std::uint32_t>(copySamples * sizeof(float));
  data.chunk->stride = static_cast<std::int32_t>(streamState.buffer->channels * sizeof(float));
  pw_stream_queue_buffer(streamState.stream, pwBuffer);

  if (streamState.cursor >= sampleCount && !streamState.draining) {
    streamState.draining = true;
    pw_stream_flush(streamState.stream, true);
  }
}

void PipeWireSoundOutputImpl::onStreamCloseTimer(void* userdata, std::uint64_t /*expirations*/) {
  static_cast<PipeWireSoundOutputImpl*>(userdata)->removeFinished();
}

void PipeWireSoundOutputImpl::onStartTimeoutTimer(void* userdata, std::uint64_t /*expirations*/) {
  auto* self = static_cast<PipeWireSoundOutputImpl*>(userdata);
  self->expireUnstarted();
  self->removeFinished();
  self->armStartTimeout();
}

void PipeWireSoundOutputImpl::expireUnstarted() {
  const auto now = std::chrono::steady_clock::now();
  for (auto& active : m_active) {
    if (active->finished || active->started || now - active->createdAt < kStreamStartTimeout) {
      continue;
    }
    kLog.warn(
        "sound \"{}\": stream was never linked to an output after {}s; check the media.role=Notification routing "
        "in WirePlumber (see the FAQ)",
        active->name, std::chrono::duration_cast<std::chrono::seconds>(kStreamStartTimeout).count()
    );
    active->finished = true;
  }
}

void PipeWireSoundOutputImpl::armStartTimeout() {
  if (m_startTimeoutTimer == nullptr) {
    return;
  }
  std::optional<std::chrono::steady_clock::time_point> earliest;
  for (const auto& active : m_active) {
    if (!active->finished && !active->started && (!earliest || active->createdAt < *earliest)) {
      earliest = active->createdAt;
    }
  }
  if (!earliest) {
    pw_loop_update_timer(m_loop, m_startTimeoutTimer, nullptr, nullptr, false);
    return;
  }
  const auto remaining = std::max(
      std::chrono::nanoseconds(1),
      std::chrono::duration_cast<std::chrono::nanoseconds>(
          *earliest + kStreamStartTimeout - std::chrono::steady_clock::now()
      )
  );
  const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(remaining);
  timespec value{.tv_sec = seconds.count(), .tv_nsec = (remaining - seconds).count()};
  pw_loop_update_timer(m_loop, m_startTimeoutTimer, &value, nullptr, false);
}

void PipeWireSoundOutputImpl::markFinished(ActiveStream& streamState) {
  streamState.finished = true;
  // A finished stream stays connected and keeps the sink running until destroyed. Streams cannot be
  // destroyed from their own callbacks, so close them on the next loop iteration.
  if (m_streamCloseTimer != nullptr) {
    timespec soon{.tv_sec = 0, .tv_nsec = 1};
    pw_loop_update_timer(m_loop, m_streamCloseTimer, &soon, nullptr, false);
  }
}

void PipeWireSoundOutputImpl::removeFinished() {
  std::erase_if(m_active, [](const std::unique_ptr<ActiveStream>& active) {
    if (!active->finished) {
      return false;
    }
    if (active->stream != nullptr) {
      pw_stream_destroy(active->stream);
      active->stream = nullptr;
    }
    return true;
  });
}
