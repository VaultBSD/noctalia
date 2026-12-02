#include "platform/freebsd/freebsd_oss_audio_impl.h"

#include "config/config_service.h"
#include "core/log.h"
#include "ipc/ipc_arg_parse.h"
#include "ipc/ipc_service.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

#ifdef __FreeBSD__
#include <sys/ioctl.h>
extern "C" {
#include <mixer.h>
}
#endif

namespace {

  constexpr Logger kLog("audio.oss");
  constexpr float kVolumeStepDefault = 0.05F;
  constexpr auto kPollInterval = std::chrono::milliseconds(1000);
  constexpr auto kVolumeHoldWindow = std::chrono::milliseconds(800);
  constexpr auto kVolumeHoldMinIpcInterval = std::chrono::milliseconds(50);

#ifdef __FreeBSD__
  [[nodiscard]] std::string trimCString(const char* raw, std::size_t maxLen) {
    if (raw == nullptr) {
      return {};
    }
    const std::size_t len = ::strnlen(raw, maxLen);
    std::string_view sv(raw, len);
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t')) {
      sv.remove_prefix(1);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t')) {
      sv.remove_suffix(1);
    }
    return std::string(sv);
  }

  [[nodiscard]] struct mix_dev*
  findPreferredMixerDev(struct mixer* mix, std::initializer_list<const char*> candidates) {
    if (mix == nullptr) {
      return nullptr;
    }
    for (const char* name : candidates) {
      if (struct mix_dev* dev = ::mixer_get_dev_byname(mix, name); dev != nullptr) {
        return dev;
      }
    }
    return nullptr;
  }

  [[nodiscard]] struct mix_dev* findPlayDev(struct mixer* mix) {
    return findPreferredMixerDev(mix, {"vol", "pcm", "ogain", "speaker"});
  }

  [[nodiscard]] struct mix_dev* findRecDev(struct mixer* mix) {
    return findPreferredMixerDev(mix, {"rec", "mic", "igain", "line"});
  }

  using MixerPtr = std::unique_ptr<struct mixer, decltype(&::mixer_close)>;

  [[nodiscard]] float averageVolume(const struct mix_dev* dev) noexcept {
    if (dev == nullptr) {
      return 0.0F;
    }
    return std::clamp(0.5F * (dev->vol.left + dev->vol.right), 0.0F, 1.0F);
  }

  [[nodiscard]] std::string openPathForUnit(int unit) {
    std::array<char, 64> pathBuf{};
    if (::mixer_get_path(pathBuf.data(), pathBuf.size(), unit) == 0 && pathBuf[0] != '\0') {
      return std::string(pathBuf.data());
    }
    return std::format("/dev/mixer{}", unit);
  }

  freebsd_oss::OssProbeResult freebsdProbeMixers() {
    freebsd_oss::OssProbeResult result;
    const int nMixers = ::mixer_get_nmixers();
    if (nMixers <= 0) {
      return result;
    }

    result.defaultUnit = ::mixer_get_dunit();

    for (int i = 0; i < nMixers; ++i) {
      const std::string path = openPathForUnit(i);
      const MixerPtr mix(::mixer_open(path.c_str()), &::mixer_close);
      if (mix == nullptr) {
        continue;
      }

      const int unit = mix->unit >= 0 ? mix->unit : i;
      const int mode = ::mixer_get_mode(unit);

      freebsd_oss::OssDeviceSnapshot snap;
      snap.unit = unit;
      snap.name = std::format("pcm{}", unit);

      std::string desc = trimCString(mix->ci.longname, sizeof(mix->ci.longname));
      if (desc.empty()) {
        desc = trimCString(mix->mi.name, sizeof(mix->mi.name));
      }
      snap.description = !desc.empty() ? std::move(desc) : snap.name;

      struct mix_dev* playDev = findPlayDev(mix.get());
      if ((mode < 0 || (mode & MIX_MODE_PLAY) != 0) && playDev != nullptr) {
        snap.canPlay = true;
        snap.playVolume = averageVolume(playDev);
        snap.playMuted = MIX_ISMUTE(mix.get(), playDev->devno) != 0;
      }

      struct mix_dev* recDev = findRecDev(mix.get());
      const bool hasRecMask = mix->recmask != 0;
      if (((mode >= 0 && (mode & MIX_MODE_REC) != 0) || hasRecMask) && recDev != nullptr) {
        snap.canRec = true;
        snap.recVolume = averageVolume(recDev);
        snap.recMuted = MIX_ISMUTE(mix.get(), recDev->devno) != 0;
      }

      if (snap.canPlay || snap.canRec) {
        result.devices.push_back(std::move(snap));
      }
    }

    return result;
  }

  bool freebsdSetDevVolume(int unit, bool isInput, float volume) {
    if (!std::isfinite(volume)) {
      return false;
    }
    const std::string path = openPathForUnit(unit);
    const MixerPtr mix(::mixer_open(path.c_str()), &::mixer_close);
    if (mix == nullptr) {
      return false;
    }

    struct mix_dev* dev = isInput ? findRecDev(mix.get()) : findPlayDev(mix.get());
    if (dev == nullptr) {
      return false;
    }

    // libmixer's mix_volume_t is nested inside struct mix_dev (incomplete in C++),
    // so write the 0..100 stereo volume ioctl directly via MIXER_WRITE(dev->devno).
    const float clamped = std::clamp(volume, 0.0F, 1.0F);
    const int pct = static_cast<int>(std::lround(clamped * 100.0F));
    int packed = (pct & 0x7F) | ((pct & 0x7F) << 8);
    return ::ioctl(mix->fd, MIXER_WRITE(dev->devno), &packed) == 0;
  }

  bool freebsdSetDevMuted(int unit, bool isInput, bool muted) {
    const std::string path = openPathForUnit(unit);
    const MixerPtr mix(::mixer_open(path.c_str()), &::mixer_close);
    if (mix == nullptr) {
      return false;
    }

    struct mix_dev* dev = isInput ? findRecDev(mix.get()) : findPlayDev(mix.get());
    if (dev == nullptr) {
      return false;
    }

    mix->dev = dev;
    return ::mixer_set_mute(mix.get(), muted ? MIX_MUTE : MIX_UNMUTE) == 0;
  }

  bool freebsdSetDefaultUnit(int unit) {
    if (unit < 0) {
      return false;
    }
    const std::string path = openPathForUnit(unit);
    const MixerPtr mix(::mixer_open(path.c_str()), &::mixer_close);
    if (mix == nullptr) {
      return false;
    }
    return ::mixer_set_dunit(mix.get(), unit) == 0;
  }
#endif

} // namespace

namespace freebsd_oss {

  std::optional<int> sinkUnitFromNodeId(std::uint32_t id) noexcept {
    if (id < kSinkIdBase || id >= kSourceIdBase) {
      return std::nullopt;
    }
    return static_cast<int>(id - kSinkIdBase);
  }

  std::optional<int> sourceUnitFromNodeId(std::uint32_t id) noexcept {
    if (id < kSourceIdBase || (id - kSourceIdBase) >= (kSourceIdBase - kSinkIdBase)) {
      return std::nullopt;
    }
    return static_cast<int>(id - kSourceIdBase);
  }

  AudioState buildAudioState(const OssProbeResult& probe, std::optional<int> selectedSourceUnit) {
    AudioState state;

    auto unitInRange = [](int unit) noexcept { return unit >= 0 && unit < 100; };

    std::unordered_map<std::string, int> playDescCounts;
    std::unordered_map<std::string, int> recDescCounts;
    for (const auto& dev : probe.devices) {
      if (!unitInRange(dev.unit)) {
        continue;
      }
      if (dev.canPlay) {
        ++playDescCounts[dev.description];
      }
      if (dev.canRec) {
        ++recDescCounts[dev.description];
      }
    }

    int chosenSinkUnit = -1;
    for (const auto& dev : probe.devices) {
      if (unitInRange(dev.unit) && dev.canPlay && dev.unit == probe.defaultUnit) {
        chosenSinkUnit = dev.unit;
        break;
      }
    }
    if (chosenSinkUnit < 0) {
      for (const auto& dev : probe.devices) {
        if (unitInRange(dev.unit) && dev.canPlay) {
          chosenSinkUnit = dev.unit;
          break;
        }
      }
    }

    int chosenSourceUnit = -1;
    if (selectedSourceUnit.has_value()) {
      for (const auto& dev : probe.devices) {
        if (unitInRange(dev.unit) && dev.canRec && dev.unit == *selectedSourceUnit) {
          chosenSourceUnit = dev.unit;
          break;
        }
      }
    }
    if (chosenSourceUnit < 0) {
      for (const auto& dev : probe.devices) {
        if (unitInRange(dev.unit) && dev.canRec && dev.unit == probe.defaultUnit) {
          chosenSourceUnit = dev.unit;
          break;
        }
      }
    }
    if (chosenSourceUnit < 0) {
      for (const auto& dev : probe.devices) {
        if (unitInRange(dev.unit) && dev.canRec) {
          chosenSourceUnit = dev.unit;
          break;
        }
      }
    }

    for (const auto& dev : probe.devices) {
      if (!unitInRange(dev.unit)) {
        continue;
      }
      if (dev.canPlay) {
        AudioNode node;
        node.id = kSinkIdBase + static_cast<std::uint32_t>(dev.unit);
        node.name = dev.name;
        node.description =
            playDescCounts[dev.description] > 1 ? std::format("{} ({})", dev.description, dev.name) : dev.description;
        node.mediaClass = "Audio/Sink";
        node.volume = std::clamp(dev.playVolume, 0.0F, 1.0F);
        node.muted = dev.playMuted;
        node.channelCount = 2;
        node.isDefault = dev.unit == chosenSinkUnit;
        node.available = true;
        if (node.isDefault) {
          state.defaultSinkId = node.id;
        }
        state.sinks.push_back(std::move(node));
      }

      if (dev.canRec) {
        AudioNode node;
        node.id = kSourceIdBase + static_cast<std::uint32_t>(dev.unit);
        node.name = dev.name;
        node.description =
            recDescCounts[dev.description] > 1 ? std::format("{} ({})", dev.description, dev.name) : dev.description;
        node.mediaClass = "Audio/Source";
        node.volume = std::clamp(dev.recVolume, 0.0F, 1.0F);
        node.muted = dev.recMuted;
        node.channelCount = 2;
        node.isDefault = dev.unit == chosenSourceUnit;
        node.available = true;
        if (node.isDefault) {
          state.defaultSourceId = node.id;
        }
        state.sources.push_back(std::move(node));
      }
    }

    return state;
  }

} // namespace freebsd_oss

FreebsdOssAudioOps FreebsdOssAudioImpl::defaultOps() {
#ifdef __FreeBSD__
  return FreebsdOssAudioOps{
      .probe = freebsdProbeMixers,
      .setPlayVolume = [](int unit, float volume) { return freebsdSetDevVolume(unit, false, volume); },
      .setPlayMuted = [](int unit, bool muted) { return freebsdSetDevMuted(unit, false, muted); },
      .setRecVolume = [](int unit, float volume) { return freebsdSetDevVolume(unit, true, volume); },
      .setRecMuted = [](int unit, bool muted) { return freebsdSetDevMuted(unit, true, muted); },
      .setDefaultUnit = freebsdSetDefaultUnit,
  };
#else
  return FreebsdOssAudioOps{
      .probe = [] { return freebsd_oss::OssProbeResult{}; },
      .setPlayVolume = [](int, float) { return false; },
      .setPlayMuted = [](int, bool) { return false; },
      .setRecVolume = [](int, float) { return false; },
      .setRecMuted = [](int, bool) { return false; },
      .setDefaultUnit = [](int) { return false; },
  };
#endif
}

FreebsdOssAudioImpl::FreebsdOssAudioImpl(FreebsdOssAudioOps ops) : m_ops(std::move(ops)) {
  refreshFromOps(false);
  m_hasConnected = true;
  m_lastPollAt = std::chrono::steady_clock::now();

  const AudioNode* sink = defaultSink();
  kLog.info(
      "FreeBSD OSS audio active ({} output(s), {} input(s), default output: {})", m_state.sinks.size(),
      m_state.sources.size(), sink != nullptr ? audioDeviceLabel(*sink) : "none"
  );
}

int FreebsdOssAudioImpl::pollTimeoutMs() const noexcept {
  const auto elapsed = std::chrono::steady_clock::now() - m_lastPollAt;
  if (elapsed >= kPollInterval) {
    return 0;
  }
  const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(kPollInterval - elapsed);
  return static_cast<int>(std::max<std::chrono::milliseconds::rep>(1, remaining.count()));
}

void FreebsdOssAudioImpl::dispatch() {
  const auto now = std::chrono::steady_clock::now();
  if (now - m_lastPollAt < kPollInterval) {
    return;
  }
  m_lastPollAt = now;
  refreshFromOps(true);
}

void FreebsdOssAudioImpl::refreshFromOps(bool notifyIfChanged) {
  const freebsd_oss::OssProbeResult probe = m_ops.probe ? m_ops.probe() : freebsd_oss::OssProbeResult{};
  AudioState next = freebsd_oss::buildAudioState(probe, m_selectedSourceUnit);
  if (next == m_state) {
    return;
  }
  m_state = std::move(next);
  ++m_changeSerial;
  if (notifyIfChanged && m_changeCallback) {
    m_changeCallback();
  }
}

const AudioNode* FreebsdOssAudioImpl::findSink(std::uint32_t id) const noexcept {
  for (const auto& sink : m_state.sinks) {
    if (sink.id == id) {
      return &sink;
    }
  }
  return nullptr;
}

const AudioNode* FreebsdOssAudioImpl::findSource(std::uint32_t id) const noexcept {
  for (const auto& source : m_state.sources) {
    if (source.id == id) {
      return &source;
    }
  }
  return nullptr;
}

const AudioNode* FreebsdOssAudioImpl::defaultSink() const noexcept {
  if (m_state.defaultSinkId != 0U) {
    if (const AudioNode* sink = findSink(m_state.defaultSinkId); sink != nullptr) {
      return sink;
    }
  }
  return !m_state.sinks.empty() ? &m_state.sinks.front() : nullptr;
}

const AudioNode* FreebsdOssAudioImpl::defaultSource() const noexcept {
  if (m_state.defaultSourceId != 0U) {
    if (const AudioNode* source = findSource(m_state.defaultSourceId); source != nullptr) {
      return source;
    }
  }
  return !m_state.sources.empty() ? &m_state.sources.front() : nullptr;
}

void FreebsdOssAudioImpl::setSinkVolume(std::uint32_t id, float volume) {
  if (!std::isfinite(volume) || findSink(id) == nullptr) {
    return;
  }
  const auto unit = freebsd_oss::sinkUnitFromNodeId(id);
  if (!unit.has_value() || !m_ops.setPlayVolume) {
    return;
  }
  const float clamped = std::clamp(volume, 0.0F, 1.0F);
  if (!m_ops.setPlayVolume(*unit, clamped)) {
    kLog.warn("failed to set playback volume on pcm{}", *unit);
    return;
  }
  refreshFromOps(true);
}

void FreebsdOssAudioImpl::setSinkMuted(std::uint32_t id, bool muted) {
  if (findSink(id) == nullptr) {
    return;
  }
  const auto unit = freebsd_oss::sinkUnitFromNodeId(id);
  if (!unit.has_value() || !m_ops.setPlayMuted) {
    return;
  }
  if (!m_ops.setPlayMuted(*unit, muted)) {
    kLog.warn("failed to set playback mute on pcm{}", *unit);
    return;
  }
  refreshFromOps(true);
}

void FreebsdOssAudioImpl::setDefaultSink(std::uint32_t id) {
  if (findSink(id) == nullptr) {
    return;
  }
  const auto unit = freebsd_oss::sinkUnitFromNodeId(id);
  if (!unit.has_value() || !m_ops.setDefaultUnit) {
    return;
  }
  if (!m_ops.setDefaultUnit(*unit)) {
    kLog.warn("failed to switch hw.snd.default_unit to pcm{}", *unit);
    return;
  }
  refreshFromOps(true);
}

void FreebsdOssAudioImpl::setSourceVolume(std::uint32_t id, float volume) {
  if (!std::isfinite(volume) || findSource(id) == nullptr) {
    return;
  }
  const auto unit = freebsd_oss::sourceUnitFromNodeId(id);
  if (!unit.has_value() || !m_ops.setRecVolume) {
    return;
  }
  const float clamped = std::clamp(volume, 0.0F, 1.0F);
  if (!m_ops.setRecVolume(*unit, clamped)) {
    kLog.warn("failed to set capture volume on pcm{}", *unit);
    return;
  }
  refreshFromOps(true);
}

void FreebsdOssAudioImpl::setSourceMuted(std::uint32_t id, bool muted) {
  if (findSource(id) == nullptr) {
    return;
  }
  const auto unit = freebsd_oss::sourceUnitFromNodeId(id);
  if (!unit.has_value() || !m_ops.setRecMuted) {
    return;
  }
  if (!m_ops.setRecMuted(*unit, muted)) {
    kLog.warn("failed to set capture mute on pcm{}", *unit);
    return;
  }
  refreshFromOps(true);
}

void FreebsdOssAudioImpl::setDefaultSource(std::uint32_t id) {
  const auto unit = freebsd_oss::sourceUnitFromNodeId(id);
  if (!unit.has_value() || findSource(id) == nullptr) {
    return;
  }
  m_selectedSourceUnit = unit;
  refreshFromOps(true);
}

void FreebsdOssAudioImpl::setVolume(float volume) {
  if (const AudioNode* sink = defaultSink(); sink != nullptr) {
    setSinkVolume(sink->id, volume);
  }
}

void FreebsdOssAudioImpl::setMuted(bool muted) {
  if (const AudioNode* sink = defaultSink(); sink != nullptr) {
    setSinkMuted(sink->id, muted);
  }
}

void FreebsdOssAudioImpl::setMicVolume(float volume) {
  if (const AudioNode* source = defaultSource(); source != nullptr) {
    setSourceVolume(source->id, volume);
  }
}

void FreebsdOssAudioImpl::setMicMuted(bool muted) {
  if (const AudioNode* source = defaultSource(); source != nullptr) {
    setSourceMuted(source->id, muted);
  }
}

void FreebsdOssAudioImpl::emitVolumePreview(bool isInput, std::uint32_t id, float volume) const {
  if (!m_volumePreviewCallback) {
    return;
  }
  const AudioNode* node = isInput ? findSource(id) : findSink(id);
  const bool muted = node != nullptr ? node->muted : false;
  m_volumePreviewCallback(isInput, id, std::clamp(volume, 0.0F, 1.0F), muted);
}

float FreebsdOssAudioImpl::relativeAdjustTarget(
    int gesture, float baseStep, float direction, float current, float maxVolume
) {
  const auto now = std::chrono::steady_clock::now();
  const bool held = m_relativeAdjust.gesture == gesture && (now - m_relativeAdjust.lastAt) <= kVolumeHoldWindow;

  if (held && (now - m_relativeAdjust.lastAt) < kVolumeHoldMinIpcInterval) {
    return m_relativeAdjust.target;
  }

  m_relativeAdjust.gesture = gesture;
  m_relativeAdjust.lastAt = now;

  if (!held) {
    m_relativeAdjust.target = std::clamp(current + direction * baseStep, 0.0F, maxVolume);
    return m_relativeAdjust.target;
  }

  m_relativeAdjust.target = std::clamp(m_relativeAdjust.target + direction * baseStep, 0.0F, maxVolume);
  return m_relativeAdjust.target;
}

void FreebsdOssAudioImpl::registerIpc(IpcService& ipc, const ConfigService& config) {
  // OSS hardware mixer scales linearly to [0, 1].
  const auto maxVolume = [&config] { return std::min(1.0F, maxAudioVolume(config.config().audio)); };
  const auto* parseVolumeValueError =
      "error: invalid volume value (use percent like 65 or 65%, or normalized like 0.65)\n";
  const auto* parseVolumeStepError = "error: invalid volume step (use percent like 5 or 5%, or normalized like 0.05)\n";

  ipc.bind(
      noctalia::cli::msg::volumeSet, [this, maxVolume, parseVolumeValueError](const std::string& args) -> std::string {
        const auto parts = noctalia::ipc::splitWords(args);
        if (parts.size() != 1) {
          return "error: volume-set requires <value>\n";
        }
        const auto* sink = defaultSink();
        if (sink == nullptr) {
          return "error: no default output\n";
        }
        const auto amount = noctalia::ipc::parseNormalizedOrPercent(parts[0], maxVolume() * 100.0F);
        if (!amount.has_value()) {
          return parseVolumeValueError;
        }
        setVolume(std::clamp(*amount, 0.0F, maxVolume()));
        return "ok\n";
      }
  );

  ipc.bind(
      noctalia::cli::msg::volumeUp, [this, maxVolume, parseVolumeStepError](const std::string& args) -> std::string {
        const auto parts = noctalia::ipc::splitWords(args);
        if (parts.size() > 1) {
          return "error: volume-up accepts at most one optional [step]\n";
        }
        const auto* sink = defaultSink();
        if (sink == nullptr) {
          return "error: no default output\n";
        }
        const auto step = parts.empty() ? std::optional<float>(kVolumeStepDefault)
                                        : noctalia::ipc::parseNormalizedOrPercent(parts[0], maxVolume() * 100.0F);
        if (!step.has_value()) {
          return parseVolumeStepError;
        }
        setVolume(relativeAdjustTarget(1, *step, 1.0F, sink->volume, maxVolume()));
        return "ok\n";
      }
  );

  ipc.bind(
      noctalia::cli::msg::volumeDown, [this, maxVolume, parseVolumeStepError](const std::string& args) -> std::string {
        const auto parts = noctalia::ipc::splitWords(args);
        if (parts.size() > 1) {
          return "error: volume-down accepts at most one optional [step]\n";
        }
        const auto* sink = defaultSink();
        if (sink == nullptr) {
          return "error: no default output\n";
        }
        const auto step = parts.empty() ? std::optional<float>(kVolumeStepDefault)
                                        : noctalia::ipc::parseNormalizedOrPercent(parts[0], maxVolume() * 100.0F);
        if (!step.has_value()) {
          return parseVolumeStepError;
        }
        setVolume(relativeAdjustTarget(2, *step, -1.0F, sink->volume, maxVolume()));
        return "ok\n";
      }
  );

  ipc.bind(noctalia::cli::msg::volumeMute, [this](const std::string&) -> std::string {
    const auto* sink = defaultSink();
    if (sink == nullptr) {
      return "error: no default output\n";
    }
    setMuted(!sink->muted);
    return "ok\n";
  });

  ipc.bind(
      noctalia::cli::msg::micVolumeSet,
      [this, maxVolume, parseVolumeValueError](const std::string& args) -> std::string {
        const auto parts = noctalia::ipc::splitWords(args);
        if (parts.size() != 1) {
          return "error: mic-volume-set requires <value>\n";
        }
        const auto* source = defaultSource();
        if (source == nullptr) {
          return "error: no default input\n";
        }
        const auto amount = noctalia::ipc::parseNormalizedOrPercent(parts[0], maxVolume() * 100.0F);
        if (!amount.has_value()) {
          return parseVolumeValueError;
        }
        setMicVolume(std::clamp(*amount, 0.0F, maxVolume()));
        return "ok\n";
      }
  );

  ipc.bind(
      noctalia::cli::msg::micVolumeUp, [this, maxVolume, parseVolumeStepError](const std::string& args) -> std::string {
        const auto parts = noctalia::ipc::splitWords(args);
        if (parts.size() > 1) {
          return "error: mic-volume-up accepts at most one optional [step]\n";
        }
        const auto* source = defaultSource();
        if (source == nullptr) {
          return "error: no default input\n";
        }
        const auto step = parts.empty() ? std::optional<float>(kVolumeStepDefault)
                                        : noctalia::ipc::parseNormalizedOrPercent(parts[0], maxVolume() * 100.0F);
        if (!step.has_value()) {
          return parseVolumeStepError;
        }
        setMicVolume(relativeAdjustTarget(3, *step, 1.0F, source->volume, maxVolume()));
        return "ok\n";
      }
  );

  ipc.bind(
      noctalia::cli::msg::micVolumeDown,
      [this, maxVolume, parseVolumeStepError](const std::string& args) -> std::string {
        const auto parts = noctalia::ipc::splitWords(args);
        if (parts.size() > 1) {
          return "error: mic-volume-down accepts at most one optional [step]\n";
        }
        const auto* source = defaultSource();
        if (source == nullptr) {
          return "error: no default input\n";
        }
        const auto step = parts.empty() ? std::optional<float>(kVolumeStepDefault)
                                        : noctalia::ipc::parseNormalizedOrPercent(parts[0], maxVolume() * 100.0F);
        if (!step.has_value()) {
          return parseVolumeStepError;
        }
        setMicVolume(relativeAdjustTarget(4, *step, -1.0F, source->volume, maxVolume()));
        return "ok\n";
      }
  );

  ipc.bind(noctalia::cli::msg::micMute, [this](const std::string&) -> std::string {
    const auto* source = defaultSource();
    if (source == nullptr) {
      return "error: no default input\n";
    }
    setMicMuted(!source->muted);
    return "ok\n";
  });
}
