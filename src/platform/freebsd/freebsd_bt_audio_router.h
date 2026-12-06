#pragma once

#include "core/timer_manager.h"
#include "dbus/bluetooth/bluetooth_types.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace freebsd_bt_audio {

  inline constexpr std::string_view kBtSinkName = "bsdbluez_headset";
  inline constexpr std::string_view kBtSourceName = "bsdbluez_headset_mic";
  inline constexpr auto kProfileSwitchSettleDelay = std::chrono::milliseconds(350);
  inline constexpr auto kDspPollInterval = std::chrono::milliseconds(100);
  inline constexpr int kMaxDspPollAttempts = 20;

  struct PulseModuleArgs {
    std::string device;
    std::string sinkName;
    std::string sourceName;
    std::string record;
    std::string rate;
    std::string channels;
    std::string sinkProperties;
    std::string sourceProperties;

    bool operator==(const PulseModuleArgs&) const = default;
  };

  struct PulseModuleInfo {
    std::uint32_t index = 0;
    std::string name;
    std::string argument;
    PulseModuleArgs parsedOssArgs;

    bool operator==(const PulseModuleInfo&) const = default;
  };

  struct PulseNodeInfo {
    std::uint32_t index = 0;
    std::string name;
    bool isMonitor = false;

    bool operator==(const PulseNodeInfo&) const = default;
  };

  struct PulseStreamInfo {
    std::uint32_t index = 0;
    std::uint32_t targetIndex = 0;
    bool hasTargetIndex = false;

    bool operator==(const PulseStreamInfo&) const = default;
  };

  struct PulseSnapshot {
    bool available = false;
    std::string defaultSinkName;
    std::string defaultSourceName;
    std::vector<PulseModuleInfo> modules;
    std::vector<PulseNodeInfo> sinks;
    std::vector<PulseNodeInfo> sources;
    std::vector<PulseStreamInfo> sinkInputs;
    std::vector<PulseStreamInfo> sourceOutputs;

    bool operator==(const PulseSnapshot&) const = default;
  };

  /// Sanitizes a Bluetooth device alias for PulseAudio `device.description="..."` modargs.
  [[nodiscard]] std::string sanitizePulseDescription(std::string_view text);

  /// Returns true when path is a safe OSS `/dev/...` device node path.
  [[nodiscard]] bool isValidOssDevicePath(std::string_view path) noexcept;

  /// Parses `module-oss` argument key=value pairs (honoring quoted values).
  [[nodiscard]] PulseModuleArgs parseOssModuleArgs(std::string_view argument);

  /// Parses `pactl --format=json list modules` JSON output.
  [[nodiscard]] std::vector<PulseModuleInfo> parsePulseModulesJson(std::string_view jsonText);

  /// Parses `pactl list short modules` tab-separated output.
  [[nodiscard]] std::vector<PulseModuleInfo> parsePulseModulesShort(std::string_view shortText);

  /// Parses `pactl` JSON/short outputs into a PulseSnapshot (`available=false` on invalid core JSON).
  [[nodiscard]] PulseSnapshot parsePulseSnapshot(
      std::string_view infoJson, std::string_view modulesText, bool modulesIsJson, std::string_view sinksJson,
      std::string_view sourcesJson, std::string_view sinkInputsJson, std::string_view sourceOutputsJson
  );

  /// True when `mod` is a `module-oss` instance owned by `bsdbluez_headset` / `bsdbluez_headset_mic`.
  [[nodiscard]] bool isBsdBluezModule(const PulseModuleInfo& mod) noexcept;

  /// True when `mod` already matches the requested Bluetooth audio profile and OSS DSP device.
  [[nodiscard]] bool
  moduleMatchesTarget(const PulseModuleInfo& mod, std::string_view profile, std::string_view dspDevice) noexcept;

  /// Builds `pactl load-module module-oss ...` arguments for the given Bluetooth audio device.
  [[nodiscard]] std::vector<std::string> buildModuleOssLoadArgs(const BluetoothDeviceInfo& device);

  /// Selects the connected Bluetooth device with an active audio profile (`a2dp_sink` / `hfp_hf`)
  /// and a valid non-empty OSS DSP device path, or nullptr if none is active.
  [[nodiscard]] const BluetoothDeviceInfo*
  selectTargetAudioDevice(std::span<const BluetoothDeviceInfo> devices) noexcept;

  /// Resolves the best non-BT fallback sink (preferring `snap.defaultSinkName` if non-BT, else `savedSink`).
  [[nodiscard]] std::string resolveFallbackSink(const PulseSnapshot& snap, std::string_view savedSink);

  /// Resolves the best non-BT, non-monitor fallback source.
  [[nodiscard]] std::string resolveFallbackSource(const PulseSnapshot& snap, std::string_view savedSource);

} // namespace freebsd_bt_audio

struct FreebsdBluetoothAudioOps {
  std::function<freebsd_bt_audio::PulseSnapshot()> queryPulse;
  std::function<bool(const std::vector<std::string>& args)> runPactl;
  std::function<bool(const std::string& path)> checkDeviceAccessible;
  std::function<void(std::chrono::milliseconds delay, std::function<void()> callback)> scheduleTimer;
  std::function<void()> cancelTimer;
  std::function<void()> onTopologyChanged;
};

/// Idempotent FreeBSD PulseAudio router for `org.vaultbsd.bsdbluezd.Audio1` devices.
/// Cooperates with `bsdbluez-applet` when running, and routes audio standalone when absent.
class FreebsdBluetoothAudioRouter {
public:
  FreebsdBluetoothAudioRouter();
  explicit FreebsdBluetoothAudioRouter(FreebsdBluetoothAudioOps ops);
  ~FreebsdBluetoothAudioRouter();

  FreebsdBluetoothAudioRouter(const FreebsdBluetoothAudioRouter&) = delete;
  FreebsdBluetoothAudioRouter& operator=(const FreebsdBluetoothAudioRouter&) = delete;
  FreebsdBluetoothAudioRouter(FreebsdBluetoothAudioRouter&&) = delete;
  FreebsdBluetoothAudioRouter& operator=(FreebsdBluetoothAudioRouter&&) = delete;

  /// Reconciles PulseAudio `module-oss` and default sink/source/streams with current BT devices.
  void syncDevices(std::span<const BluetoothDeviceInfo> devices);

  /// Detaches `bsdbluez_headset` cleanly before `Audio1.SetCodec` restarts `bta2dpd`.
  void prepareForCodecSwitch(const BluetoothDeviceInfo& device);

  /// Re-evaluates routing after `Audio1.SetCodec` completes (or fails).
  void onCodecSwitchCompleted(std::span<const BluetoothDeviceInfo> devices);

  [[nodiscard]] const std::string& savedDefaultSink() const noexcept { return m_savedDefaultSink; }
  [[nodiscard]] const std::string& savedDefaultSource() const noexcept { return m_savedDefaultSource; }
  [[nodiscard]] bool hasPendingTransition() const noexcept { return m_pendingTransition; }
  [[nodiscard]] bool codecSwitchPending() const noexcept { return m_codecSwitchPending; }

  static FreebsdBluetoothAudioOps defaultOps(std::function<void()> onTopologyChanged = {});

private:
  struct RouteKey {
    std::string devicePath;
    std::string profile;
    std::string dspDevice;
    std::string codec;

    [[nodiscard]] bool sameEndpoint(const RouteKey& other) const noexcept {
      return devicePath == other.devicePath && profile == other.profile && dspDevice == other.dspDevice;
    }

    bool operator==(const RouteKey&) const = default;
  };

  struct TargetRoute {
    RouteKey key;
    BluetoothDeviceInfo device;

    bool operator==(const TargetRoute& other) const noexcept {
      return key == other.key
          && device.alias == other.device.alias
          && device.audioSampleRate == other.device.audioSampleRate
          && device.audioChannels == other.device.audioChannels;
    }
  };

  [[nodiscard]] static std::optional<TargetRoute> makeTargetRoute(const BluetoothDeviceInfo* dev);
  void reconcileTarget(const std::optional<TargetRoute>& nextTarget);
  void saveNonBtDefaults(const freebsd_bt_audio::PulseSnapshot& snap);
  bool detachAndRestore(const freebsd_bt_audio::PulseSnapshot& snap, bool clearSavedDefaults);
  bool
  routeStreamsToBt(const freebsd_bt_audio::PulseSnapshot& snap, std::string_view profile, bool forceDefaultAndStreams);
  void scheduleAsyncStep(std::chrono::milliseconds delay, std::function<void()> callback);
  void cancelPendingTransition();
  void attemptAttach(std::uint64_t generation, int attempt);

  FreebsdBluetoothAudioOps m_ops;
  Timer m_timer;
  bool m_hasInitialSync = false;
  bool m_codecSwitchPending = false;
  bool m_needSettleOnNextAttach = false;
  bool m_pendingTransition = false;
  std::optional<RouteKey> m_pendingRouteKey;
  std::optional<TargetRoute> m_lastTargetSnapshot;
  std::optional<RouteKey> m_attachedRoute;
  std::string m_savedDefaultSink;
  std::string m_savedDefaultSource;
  std::uint64_t m_transitionGeneration = 0;
};
