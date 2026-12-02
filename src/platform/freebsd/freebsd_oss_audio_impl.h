#pragma once

#include "pipewire/audio_types.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

struct pw_core;
struct pw_loop;
class ConfigService;
class IpcService;
class WirePlumberMixer;

namespace freebsd_oss {

  inline constexpr std::uint32_t kSinkIdBase = 100U;
  inline constexpr std::uint32_t kSourceIdBase = 200U;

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

  /// Extracts sink unit index (>= 0) from a FreeBSD OSS sink node id, or nullopt if invalid.
  [[nodiscard]] std::optional<int> sinkUnitFromNodeId(std::uint32_t id) noexcept;

  /// Extracts source unit index (>= 0) from a FreeBSD OSS source node id, or nullopt if invalid.
  [[nodiscard]] std::optional<int> sourceUnitFromNodeId(std::uint32_t id) noexcept;

} // namespace freebsd_oss

struct FreebsdOssAudioOps {
  std::function<freebsd_oss::OssProbeResult()> probe;
  std::function<bool(int unit, float volume)> setPlayVolume;
  std::function<bool(int unit, bool muted)> setPlayMuted;
  std::function<bool(int unit, float volume)> setRecVolume;
  std::function<bool(int unit, bool muted)> setRecMuted;
  std::function<bool(int unit)> setDefaultUnit;
};

/// Native FreeBSD OSS audio backend powered by libmixer(3) and hw.snd.default_unit.
class FreebsdOssAudioImpl {
public:
  static constexpr bool kSupported = true;

  using ChangeCallback = std::function<void()>;
  using VolumePreviewCallback = std::function<void(bool isInput, std::uint32_t id, float volume, bool muted)>;

  explicit FreebsdOssAudioImpl(FreebsdOssAudioOps ops = defaultOps());
  ~FreebsdOssAudioImpl() = default;

  FreebsdOssAudioImpl(const FreebsdOssAudioImpl&) = delete;
  FreebsdOssAudioImpl& operator=(const FreebsdOssAudioImpl&) = delete;
  FreebsdOssAudioImpl(FreebsdOssAudioImpl&&) = delete;
  FreebsdOssAudioImpl& operator=(FreebsdOssAudioImpl&&) = delete;

  void setChangeCallback(ChangeCallback callback) { m_changeCallback = std::move(callback); }
  void setVolumePreviewCallback(VolumePreviewCallback callback) { m_volumePreviewCallback = std::move(callback); }
  void setWirePlumberMixer(WirePlumberMixer* /*mixer*/) {}

  int fd() const noexcept { return -1; }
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

  void setProgramOutputVolume(std::uint32_t /*id*/, float /*volume*/) {}
  void setProgramOutputMuted(std::uint32_t /*id*/, bool /*muted*/) {}
  void moveProgramOutput(std::uint32_t /*programStreamId*/, std::uint32_t /*targetSinkId*/) {}

  void registerIpc(IpcService& ipc, const ConfigService& config);
  std::uint64_t changeSerial() const noexcept { return m_changeSerial; }

  void onMixerVolumeChanged(std::uint32_t /*id*/, float /*volume*/, bool /*muted*/) {}

  static FreebsdOssAudioOps defaultOps();

private:
  void refreshFromOps(bool notifyIfChanged);
  float relativeAdjustTarget(int gesture, float baseStep, float direction, float current, float maxVolume);
  const AudioNode* findSink(std::uint32_t id) const noexcept;
  const AudioNode* findSource(std::uint32_t id) const noexcept;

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
  RelativeAdjust m_relativeAdjust;
  ChangeCallback m_changeCallback;
  VolumePreviewCallback m_volumePreviewCallback;
  std::uint64_t m_changeSerial = 0;
  bool m_hasConnected = false;
};
