#pragma once

#include "pipewire/audio_types.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

struct pw_core;
struct pw_loop;
class ConfigService;
class IpcService;
class WirePlumberMixer;

namespace freebsd_oss {

  inline constexpr std::uint32_t kSinkIdBase = 100U;
  inline constexpr std::uint32_t kSourceIdBase = 200U;
  inline constexpr std::uint32_t kPulseSinkIdBase = 10000U;
  inline constexpr std::uint32_t kPulseSourceIdBase = 20000U;
  inline constexpr std::uint32_t kPulseStreamIdBase = 30000U;

  struct OssDeviceSnapshot {
    int unit = -1;
    std::string name;        // e.g. "pcm3"
    std::string description; // e.g. "Realtek ALC294 (Internal Analog)"
    bool canPlay = false;
    bool canRec = false;
    float playVolume = 0.0F;
    bool playMuted = false;
    float recVolume = 0.0F;
    bool recMuted = false;
  };

  struct OssProbeResult {
    int defaultUnit = -1;
    std::vector<OssDeviceSnapshot> devices;
  };

  /// Builds Noctalia's UI AudioState from probed FreeBSD OSS mixer units.
  [[nodiscard]] AudioState buildAudioState(const OssProbeResult& probe, std::optional<int> selectedSourceUnit);

  /// Parses `pactl --format=json` outputs into Noctalia's AudioState (returns nullopt on invalid/unavailable JSON).
  [[nodiscard]] std::optional<AudioState> parsePulseAudioState(
      std::string_view infoJson, std::string_view sinksJson, std::string_view sourcesJson,
      std::string_view sinkInputsJson
  );

  /// Extracts sink unit index (>= 0) from a FreeBSD OSS sink node id, or nullopt if invalid.
  [[nodiscard]] std::optional<int> sinkUnitFromNodeId(std::uint32_t id) noexcept;

  /// Extracts source unit index (>= 0) from a FreeBSD OSS source node id, or nullopt if invalid.
  [[nodiscard]] std::optional<int> sourceUnitFromNodeId(std::uint32_t id) noexcept;

  enum class PulseSubscribeEventKind : std::uint8_t {
    None,
    Change,
    Topology,
  };

  /// Classifies a `pactl subscribe` line into None, Change, or Topology (new/remove hotplug).
  [[nodiscard]] PulseSubscribeEventKind classifyPulseSubscribeLine(std::string_view line) noexcept;

  /// Appends a `pactl subscribe` chunk into a bounded buffer and returns the highest-priority event kind seen.
  [[nodiscard]] PulseSubscribeEventKind consumePulseSubscribeChunkKind(std::string& buffer, std::string_view chunk);

  /// Merges two PulseAudio subscribe event kinds, preserving Topology over Change over None.
  [[nodiscard]] constexpr PulseSubscribeEventKind
  mergePulseSubscribeEvent(PulseSubscribeEventKind a, PulseSubscribeEventKind b) noexcept {
    if (a == PulseSubscribeEventKind::Topology || b == PulseSubscribeEventKind::Topology) {
      return PulseSubscribeEventKind::Topology;
    }
    if (a == PulseSubscribeEventKind::Change || b == PulseSubscribeEventKind::Change) {
      return PulseSubscribeEventKind::Change;
    }
    return PulseSubscribeEventKind::None;
  }

  /// Returns true if a `pactl subscribe` line describes an audio-relevant object change.
  [[nodiscard]] bool isRelevantPulseSubscribeLine(std::string_view line) noexcept;

  /// Appends a `pactl subscribe` chunk into a bounded buffer and returns true if any complete line is relevant.
  [[nodiscard]] bool consumePulseSubscribeChunk(std::string& buffer, std::string_view chunk);

  /// Sets the PulseAudio default sink without pinning existing streams, and updates hw.snd.default_unit for OSS sinks.
  [[nodiscard]] bool applyPulseDefaultSink(
      std::uint32_t id, std::string_view name, const std::function<bool(const std::vector<std::string>&)>& runCmd,
      const std::function<bool(int)>& setDefaultUnit
  );

  /// Sets the PulseAudio default source without pinning existing capture streams.
  [[nodiscard]] bool applyPulseDefaultSource(
      std::uint32_t id, std::string_view name, const std::function<bool(const std::vector<std::string>&)>& runCmd
  );

} // namespace freebsd_oss

struct FreebsdOssAudioOps {
  std::function<freebsd_oss::OssProbeResult()> probe;
  std::function<bool(int unit, float volume)> setPlayVolume;
  std::function<bool(int unit, bool muted)> setPlayMuted;
  std::function<bool(int unit, float volume)> setRecVolume;
  std::function<bool(int unit, bool muted)> setRecMuted;
  std::function<bool(int unit)> setDefaultUnit;

  // Optional PulseAudio hooks (when present & probePulse returns a value, PulseAudio sinks,
  // sources, and sink-inputs are exposed so Bluetooth/USB/OSS PulseAudio routes appear cleanly).
  std::function<std::optional<AudioState>()> probePulse;
  std::function<bool(std::uint32_t id, std::string_view name, float volume)> setPulseSinkVolume;
  std::function<bool(std::uint32_t id, std::string_view name, bool muted)> setPulseSinkMuted;
  std::function<bool(std::uint32_t id, std::string_view name)> setPulseDefaultSink;
  std::function<bool(std::uint32_t id, std::string_view name, float volume)> setPulseSourceVolume;
  std::function<bool(std::uint32_t id, std::string_view name, bool muted)> setPulseSourceMuted;
  std::function<bool(std::uint32_t id, std::string_view name)> setPulseDefaultSource;
  std::function<bool(std::uint32_t id, float volume)> setPulseStreamVolume;
  std::function<bool(std::uint32_t id, bool muted)> setPulseStreamMuted;
  std::function<bool(std::uint32_t streamId, std::uint32_t targetSinkId, std::string_view targetSinkName)>
      movePulseStream;
  int pulseSubscribeFd = -1;
  bool enablePulseSubscribe = false;
};

/// Native FreeBSD audio backend supporting PulseAudio (`pactl`, including Bluetooth HFP/OSS modules)
/// with automatic fallback to `libmixer(3)` / `hw.snd.default_unit`.
class FreebsdOssAudioImpl {
public:
  static constexpr bool kSupported = true;

  using ChangeCallback = std::function<void()>;
  using VolumePreviewCallback = std::function<void(bool isInput, std::uint32_t id, float volume, bool muted)>;

  explicit FreebsdOssAudioImpl(FreebsdOssAudioOps ops = defaultOps());
  ~FreebsdOssAudioImpl();

  FreebsdOssAudioImpl(const FreebsdOssAudioImpl&) = delete;
  FreebsdOssAudioImpl& operator=(const FreebsdOssAudioImpl&) = delete;
  FreebsdOssAudioImpl(FreebsdOssAudioImpl&&) = delete;
  FreebsdOssAudioImpl& operator=(FreebsdOssAudioImpl&&) = delete;

  void setChangeCallback(ChangeCallback callback) { m_changeCallback = std::move(callback); }
  void setVolumePreviewCallback(VolumePreviewCallback callback) { m_volumePreviewCallback = std::move(callback); }
  void setWirePlumberMixer(WirePlumberMixer* /*mixer*/) {}

  int fd() const noexcept { return m_pulseSubscribeFd; }
  int cameraFd() const noexcept { return -1; }
  int pollTimeoutMs() const noexcept;
  void dispatch();
  void dispatchCamera() {}
  pw_core* coreHandle() const noexcept { return nullptr; }
  pw_loop* loop() const noexcept { return nullptr; }
  bool serverSupportsPassiveFollow() const noexcept { return false; }
  bool hasConnected() const noexcept { return m_hasConnected; }

  const AudioState& state() const noexcept { return m_state; }
  const PrivacyState& privacyState() const noexcept { return m_privacyState; }
  const AudioNode* defaultSink() const noexcept;
  const AudioNode* defaultSource() const noexcept;

  void setSinkVolume(std::uint32_t id, float volume);
  void setSinkMuted(std::uint32_t id, bool muted);
  void setDefaultSink(std::uint32_t id);
  void setSourceVolume(std::uint32_t id, float volume);
  void setSourceMuted(std::uint32_t id, bool muted);
  void setDefaultSource(std::uint32_t id);

  void setVolume(float volume);
  void setMuted(bool muted);
  void setMicVolume(float volume);
  void setMicMuted(bool muted);
  void emitVolumePreview(bool isInput, std::uint32_t id, float volume) const;

  void setProgramOutputVolume(std::uint32_t id, float volume);
  void setProgramOutputMuted(std::uint32_t id, bool muted);
  void moveProgramOutput(std::uint32_t programStreamId, std::uint32_t targetSinkId);
  void setApplicationVolumeSinks(const std::vector<std::string>& /*names*/) {}

  void registerIpc(IpcService& ipc, const ConfigService& config);
  std::uint64_t changeSerial() const noexcept { return m_changeSerial; }
  void refreshNow();

  void onMixerVolumeChanged(std::uint32_t /*id*/, float /*volume*/, bool /*muted*/) {}

  static FreebsdOssAudioOps defaultOps();

private:
  void refreshFromOps(bool notifyIfChanged);
  void refreshAfterControlChange();
  [[nodiscard]] std::chrono::milliseconds activePollInterval() const noexcept;
  [[nodiscard]] std::optional<float> applySinkVolume(std::uint32_t id, float volume);
  [[nodiscard]] bool applySinkMuted(std::uint32_t id, bool muted);
  [[nodiscard]] std::optional<float> applySourceVolume(std::uint32_t id, float volume);
  [[nodiscard]] bool applySourceMuted(std::uint32_t id, bool muted);
  void startPulseSubscriber() noexcept;
  void stopPulseSubscriber() noexcept;
  float relativeAdjustTarget(int gesture, float baseStep, float direction, float current, float maxVolume);
  const AudioNode* findSink(std::uint32_t id) const noexcept;
  const AudioNode* findSource(std::uint32_t id) const noexcept;
  const AudioNode* findProgramOutput(std::uint32_t id) const noexcept;

  struct RelativeAdjust {
    std::chrono::steady_clock::time_point lastAt;
    float target = 0.0F;
    int gesture = 0;
  };

  FreebsdOssAudioOps m_ops;
  AudioState m_state;
  PrivacyState m_privacyState;
  std::optional<int> m_selectedSourceUnit;
  std::chrono::steady_clock::time_point m_lastPollAt;
  std::chrono::steady_clock::time_point m_lastControlRefreshAt;
  RelativeAdjust m_relativeAdjust;
  ChangeCallback m_changeCallback;
  VolumePreviewCallback m_volumePreviewCallback;
  std::uint64_t m_changeSerial = 0;
  std::string m_pulseSubscribeBuf;
  int m_pulseSubscribeFd = -1;
  bool m_ownsPulseSubscribeFd = false;
#ifdef __FreeBSD__
  std::int64_t m_pulseSubscribePid = -1;
#endif
  bool m_hasConnected = false;
};
