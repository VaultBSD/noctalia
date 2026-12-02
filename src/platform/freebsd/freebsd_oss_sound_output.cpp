#include "platform/freebsd/freebsd_oss_sound_output.h"

#include "core/log.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <utility>

#ifdef __FreeBSD__
#include <sys/soundcard.h>
#endif

namespace {

  constexpr Logger kLog("sound.oss");
  constexpr std::size_t kMaxPendingSounds = 4;

#ifdef __FreeBSD__
#ifdef AFMT_S16_NE
  constexpr int kNativeS16Fmt = AFMT_S16_NE;
#else
  constexpr int kNativeS16Fmt = AFMT_S16_LE;
#endif

  struct ScopedDspFd {
    int fd = -1;
    explicit ScopedDspFd(int rawFd) noexcept : fd(rawFd) {}
    ~ScopedDspFd() {
      if (fd >= 0) {
        ::close(fd);
      }
    }
    ScopedDspFd(const ScopedDspFd&) = delete;
    ScopedDspFd& operator=(const ScopedDspFd&) = delete;
  };

  bool freebsdDspPlayPcm(std::span<const std::int16_t> pcm, std::uint32_t sampleRate, std::uint32_t channels) {
    if (pcm.empty() || sampleRate == 0U || channels == 0U) {
      return false;
    }

    const ScopedDspFd dsp{::open("/dev/dsp", O_WRONLY | O_CLOEXEC)};
    if (dsp.fd < 0) {
      return false;
    }

    int fmt = kNativeS16Fmt;
    int ch = static_cast<int>(channels);
    int rate = static_cast<int>(sampleRate);
    if (::ioctl(dsp.fd, SNDCTL_DSP_SETFMT, &fmt) < 0
        || ::ioctl(dsp.fd, SNDCTL_DSP_CHANNELS, &ch) < 0
        || ::ioctl(dsp.fd, SNDCTL_DSP_SPEED, &rate) < 0
        || fmt != kNativeS16Fmt
        || ch != static_cast<int>(channels)) {
      return false;
    }

    const auto* bytes = reinterpret_cast<const std::uint8_t*>(pcm.data());
    std::size_t remaining = pcm.size_bytes();
    std::size_t offset = 0;
    while (remaining > 0) {
      const ssize_t written = ::write(dsp.fd, bytes + offset, remaining);
      if (written < 0) {
        if (errno == EINTR) {
          continue;
        }
        return false;
      }
      if (written == 0) {
        return false;
      }
      offset += static_cast<std::size_t>(written);
      remaining -= static_cast<std::size_t>(written);
    }

    return true;
  }
#endif

} // namespace

namespace freebsd_oss {

  std::vector<std::int16_t> convertFloatToS16Le(std::span<const float> samples, float gain) {
    std::vector<std::int16_t> pcm(samples.size());
    const float safeGain = std::isfinite(gain) ? std::clamp(gain, 0.0F, 1.0F) : 0.0F;
    for (std::size_t i = 0; i < samples.size(); ++i) {
      const float sample = std::isfinite(samples[i]) ? samples[i] : 0.0F;
      const float scaled = std::clamp(sample * safeGain, -1.0F, 1.0F);
      pcm[i] = static_cast<std::int16_t>(std::lround(scaled * 32767.0F));
    }
    return pcm;
  }

} // namespace freebsd_oss

FreebsdOssDspOps FreebsdOssSoundOutputImpl::defaultOps() {
#ifdef __FreeBSD__
  return FreebsdOssDspOps{
      .playPcm = freebsdDspPlayPcm,
  };
#else
  return FreebsdOssDspOps{
      .playPcm = [](std::span<const std::int16_t>, std::uint32_t, std::uint32_t) { return false; },
  };
#endif
}

FreebsdOssSoundOutputImpl::FreebsdOssSoundOutputImpl(FreebsdOssDspOps ops) : m_ops(std::move(ops)) {
  m_worker = std::thread(&FreebsdOssSoundOutputImpl::workerLoop, this);
}

FreebsdOssSoundOutputImpl::~FreebsdOssSoundOutputImpl() {
  {
    const std::scoped_lock lock(m_mutex);
    m_stopping = true;
    m_queue.clear();
  }
  m_cv.notify_all();
  if (m_worker.joinable()) {
    m_worker.join();
  }
}

void FreebsdOssSoundOutputImpl::setVolume(float volume) {
  const std::scoped_lock lock(m_mutex);
  m_volume = std::clamp(volume, 0.0F, 1.0F);
}

void FreebsdOssSoundOutputImpl::play(
    const std::string& name, const std::shared_ptr<const SoundBuffer>& buffer, float volume
) {
  if (buffer == nullptr || buffer->samples.empty()) {
    return;
  }

  {
    const std::scoped_lock lock(m_mutex);
    m_volume = std::clamp(volume, 0.0F, 1.0F);
    if (m_stopping || m_volume <= 0.0F) {
      return;
    }

    for (const auto& pending : m_queue) {
      if (pending.buffer.get() == buffer.get() || pending.name == name) {
        return;
      }
    }
    if (m_queue.size() >= kMaxPendingSounds) {
      m_queue.pop_front();
    }
    m_queue.push_back(PendingSound{.name = name, .buffer = buffer});
  }
  m_cv.notify_one();
}

void FreebsdOssSoundOutputImpl::workerLoop() {
  while (true) {
    PendingSound item;
    float vol = 1.0F;
    {
      std::unique_lock lock(m_mutex);
      m_cv.wait(lock, [this] { return m_stopping || !m_queue.empty(); });
      if (m_stopping && m_queue.empty()) {
        return;
      }
      item = std::move(m_queue.front());
      m_queue.pop_front();
      vol = m_volume;
    }

    if (item.buffer == nullptr || item.buffer->samples.empty() || vol <= 0.0F || !m_ops.playPcm) {
      continue;
    }

    const float playbackGain = std::pow(std::clamp(vol, 0.0F, 1.0F), kUiSoundGamma);
    const std::vector<std::int16_t> pcm = freebsd_oss::convertFloatToS16Le(item.buffer->samples, playbackGain);
    if (!m_ops.playPcm(pcm, item.buffer->sampleRate, item.buffer->channels)) {
      kLog.debug("sound \"{}\": /dev/dsp playback unavailable", item.name);
    }
  }
}
