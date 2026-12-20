#pragma once

#include "core/platform_backends.h"
#include "core/platform_service.h"
#include "pipewire/audio_glyphs.h"
#include "pipewire/audio_types.h"
#include "platform/freebsd/freebsd_oss_audio_impl.h"
#include "system/v4l2_camera.h"

#include <chrono>
#include <concepts>
#include <cstdint>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <spa/param/param.h>
#include <string>
#include <unordered_map>
#include <vector>

struct pw_context;
struct pw_core;
struct pw_core_info;
struct pw_loop;
struct pw_registry;
struct spa_hook;
struct spa_dict;
class ConfigService;
class IpcService;
class WirePlumberMixer;

class PipeWireAudioImpl {
public:
  static constexpr bool kSupported = true;

  using ChangeCallback = std::function<void()>;
  using VolumePreviewCallback = std::function<void(bool isInput, std::uint32_t id, float volume, bool muted)>;

  PipeWireAudioImpl();
  ~PipeWireAudioImpl();

  PipeWireAudioImpl(const PipeWireAudioImpl&) = delete;
  PipeWireAudioImpl& operator=(const PipeWireAudioImpl&) = delete;

  void setChangeCallback(ChangeCallback callback) { m_changeCallback = std::move(callback); }
  void setVolumePreviewCallback(VolumePreviewCallback callback) { m_volumePreviewCallback = std::move(callback); }

  // WirePlumber mixer used for device volume/mute (keeps pavucontrol/pulse in sync). Writes made
  // before it finishes connecting are queued and flushed on activation.
  void setWirePlumberMixer(WirePlumberMixer* mixer) { m_wpMixer = mixer; }
  void setApplicationVolumeSinks(const std::vector<std::string>& names);

  // Poll integration
  int fd() const noexcept;
  int cameraFd() const noexcept { return m_cameraWatch.has_value() ? m_cameraWatch->fd() : -1; }
  int pollTimeoutMs() const noexcept;
  void dispatch();
  void dispatchCamera();
  pw_core* coreHandle() const noexcept { return m_core; }
  pw_loop* loop() const noexcept { return m_loop; }
  bool serverSupportsPassiveFollow() const noexcept { return m_serverSupportsPassiveFollow; }
  // True once the first sync with the daemon has completed; stays true across reconnects.
  bool hasConnected() const noexcept { return m_hasConnected; }

  // State
  const AudioState& state() const noexcept { return m_state; }
  const PrivacyState& privacyState() const noexcept { return m_privacyState; }
  const AudioNode* defaultSink() const noexcept;
  const AudioNode* defaultSource() const noexcept;

  // Control
  void setSinkVolume(std::uint32_t id, float volume);
  void setSinkMuted(std::uint32_t id, bool muted);
  void setDefaultSink(std::uint32_t id);
  void setSourceVolume(std::uint32_t id, float volume);
  void setSourceMuted(std::uint32_t id, bool muted);
  void setDefaultSource(std::uint32_t id);

  // Convenience (operates on default sink/source)
  void setVolume(float volume);
  void setMuted(bool muted);
  void setMicVolume(float volume);
  void setMicMuted(bool muted);
  void emitVolumePreview(bool isInput, std::uint32_t id, float volume) const;

  // Application volume rows control either a playback stream or its sink. Only streams can move.
  void setProgramOutputVolume(std::uint32_t id, float volume);
  void setProgramOutputMuted(std::uint32_t id, bool muted);
  void moveProgramOutput(std::uint32_t programStreamId, std::uint32_t targetSinkId);

  // Registers audio-related IPC commands (set/raise/lower-volume, mute, set/raise/lower-mic-volume, mute-mic).
  void registerIpc(IpcService& ipc, const ConfigService& config);

  std::uint64_t changeSerial() const noexcept { return m_changeSerial; }

  // Called from C callbacks in the .cpp - must be public
  struct DeviceRouteData {
    std::int32_t index = -1;
    std::int32_t device = -1;
    std::uint32_t direction = 0;
    std::int32_t priority = 0;
    std::uint32_t available = SPA_PARAM_AVAILABILITY_unknown;
    bool muted = false;
  };
  struct NodeData {
    PipeWireAudioImpl* service = nullptr;
    std::uint32_t id = 0;
    std::uint64_t serial = 0;
    std::uint32_t clientId = 0;
    std::string name;
    std::string description;
    std::string applicationName;
    std::string applicationId;
    std::string applicationBinary;
    std::string streamTitle;
    std::string mediaName;
    std::string iconName;
    std::string mediaClass;
    std::string linkGroup;
    std::string targetObject;
    std::string nodeTarget;
    bool nodePassive = false;
    bool nodeVirtual = false;
    bool streamCaptureSink = false;
    bool streamClassificationReady = false;
    bool hasReadablePropsParam = false;
    bool hasReadableRouteParam = false;
    float volume = 1.0F;
    // Software / node-route mute from PipeWire props (SPA_PARAM_Props, node routes). For device nodes
    // swMute mirrors the authoritative mixer-api mute.
    bool swMute = false;
    bool nodeRouteMute = false;
    // Monitor-port mute (SPA_PROP_monitorMute). Route-less virtual sources such as EasyEffects'
    // null-audio-sink capture from monitor ports, which ignore SPA_PROP_mute unless the node sets
    // monitor.channel-volumes.
    bool monitorMute = false;
    // Effective mute for UI (includes device-route mute).
    bool muted = false;
    std::uint32_t channelCount = 0;
    std::uint32_t deviceId = 0;
    // Binds this node to the matching route.device from its card's ParamRoute table.
    std::int32_t profileDevice = -1;
    bool hasRoute = false;
    std::int32_t routeIndex = -1;
    std::int32_t routeDevice = -1;
    std::uint32_t routeDirection = 0;
    std::vector<DeviceRouteData> routes;
    float lastWrittenVolume = -1.0F;
    std::chrono::steady_clock::time_point volumeWriteGuardUntil;
    struct pw_node* proxy = nullptr;
    spa_hook* listener = nullptr;

    const std::string& requestedTarget() const { return targetObject.empty() ? nodeTarget : targetObject; }
  };
  struct ClientData {
    PipeWireAudioImpl* service = nullptr;
    std::uint32_t id = 0;
    std::string name;
    std::string appId;
    std::string binary;
    std::string iconName;
    struct pw_client* proxy = nullptr;
    spa_hook* listener = nullptr;
  };
  struct DeviceData {
    PipeWireAudioImpl* service = nullptr;
    std::uint32_t id = 0;
    struct pw_device* proxy = nullptr;
    spa_hook* listener = nullptr;
    std::vector<DeviceRouteData> routes;
  };
  struct LinkData {
    std::uint32_t id = 0;
    std::uint32_t outputNodeId = 0;
    std::uint32_t inputNodeId = 0;
  };
  void onCoreInfo(const struct pw_core_info* info);
  void onCoreDone(std::uint32_t id, int sequence);
  void onCoreError(std::uint32_t id, int sequence, int result, const char* message);
  void onRegistryGlobal(std::uint32_t id, const char* type, std::uint32_t version, const struct spa_dict* props);
  void onRegistryGlobalRemove(std::uint32_t id);
  void onClientInfo(std::uint32_t id, const struct pw_client_info* info);
  void onDeviceInfo(std::uint32_t id, const struct pw_device_info* info);
  void onDeviceParam(
      std::uint32_t id, std::uint32_t paramId, std::uint32_t index, std::uint32_t next, const struct spa_pod* param
  );
  void onNodeInfo(std::uint32_t id, const struct pw_node_info* info);
  void onNodeParam(
      std::uint32_t id, std::uint32_t paramId, std::uint32_t index, std::uint32_t next, const struct spa_pod* param
  );
  void parseDefaultNodes(const struct spa_dict* props);

  // Authoritative device volume/mute from WirePlumber's mixer-api (see setWirePlumberMixer).
  void onMixerVolumeChanged(std::uint32_t id, float volume, bool muted);
  void onTargetObjectMetadata(std::uint32_t subject, const std::string& target);

private:
  [[nodiscard]] bool connectRemote();
  void disconnectRemote(bool notifyState);
  void scheduleReconnect();
  void handleConnectionLoss();
  void announceConnection();

  bool m_pendingDefaultAudioDevicePropsEnum = false;
  void enumDefaultAudioDeviceParams();

  void rebuildState();
  void groupApplicationVolumeSinks(AudioState& state) const;
  void requestCameraScan(std::chrono::steady_clock::time_point now);
  void pollCameraApps();
  enum class NumericTarget : std::uint8_t { ObjectSerial, NodeId };
  std::uint32_t resolveTargetSink(const std::string& target, NumericTarget numericTarget) const;
  void refreshNodeIdentity(NodeData& nd);
  void applyVolumePropsFromDict(NodeData& nd, const spa_dict* props, bool applyMixerFieldsFromDict = true);
  void recomputeEffectiveMute(NodeData& nd);
  void setNodeVolume(std::uint32_t id, float volume);
  void setNodeMuted(std::uint32_t id, bool muted);

  // Target volume for one relative-adjust event: current + base step for a tap, or a
  // repeat-rate-independent velocity ramp accumulated on a gesture-local target while held.
  // `gesture` identifies the control and direction (e.g. sink-up vs mic-down) so switching gesture
  // restarts the ramp from `current`.
  float relativeAdjustTarget(int gesture, float baseStep, float direction, float current, float maxVolume);
  struct RelativeAdjust {
    std::chrono::steady_clock::time_point lastAt;
    float target = 0.0F;
    int gesture = 0;
  };
  RelativeAdjust m_relativeAdjust;
  void setDefaultNode(std::uint32_t id, const char* key);

  // Writes a node's volume directly (device nodes via mixer-api, program streams via SPA props) and
  // optimistically updates local state. Returns true if the local volume changed.
  bool applyNodeVolume(std::uint32_t id, float volume);
  // Records a program-stream write so stale SPA_PARAM_Props echoes can be rejected until the daemon
  // confirms it. Device nodes are authoritative through mixer-api and skip this.
  void noteVolumeWritten(NodeData& nd, float volume);

  std::unordered_map<std::string, float> m_userAppVolumes;

  pw_loop* m_loop = nullptr;
  pw_context* m_context = nullptr;
  pw_core* m_core = nullptr;
  pw_registry* m_registry = nullptr;
  struct pw_metadata* m_defaultMetadata = nullptr;

  // Listener hooks (must outlive the objects they listen to)
  spa_hook* m_coreListener = nullptr;
  spa_hook* m_registryListener = nullptr;

  std::string m_serverVersion;
  bool m_serverSupportsPassiveFollow = false;
  int m_initialSyncSequence = -1;
  bool m_connectionLossPending = false;
  bool m_connectionAnnouncementPending = false;
  bool m_reconnecting = false;
  bool m_hasConnected = false;
  std::chrono::steady_clock::time_point m_reconnectAt;
  std::chrono::milliseconds m_reconnectDelay{250};

  std::unordered_map<std::uint32_t, std::unique_ptr<NodeData>> m_nodes;
  std::unordered_map<std::uint32_t, ClientData> m_clients;
  std::unordered_map<std::uint32_t, DeviceData> m_devices;
  std::unordered_map<std::uint32_t, LinkData> m_links;
  std::vector<std::string> m_applicationVolumeSinks;
  // Explicit stream routes from the "default" metadata, keyed by subject node id. Held here rather
  // than on NodeData: the metadata is authoritative and independent of node registration order,
  // while targetObject and nodeTarget are the node's own creation-time properties.
  std::unordered_map<std::uint32_t, std::string> m_metadataTargetObjects;
  std::vector<std::function<void()>> m_metadataCleanups;
  std::string m_defaultSinkName;
  std::string m_defaultSourceName;
  AudioState m_state;
  PrivacyState m_privacyState;
  // Direct V4L2 camera users, sorted. Only users that held a device for the hold time are listed.
  std::vector<std::string> m_cameraApps;
  struct PendingCameraApp {
    std::string app;
    std::chrono::steady_clock::time_point firstSeen;
  };
  // Users seen by a scan but not yet held long enough to be reported.
  std::vector<PendingCameraApp> m_cameraPending;
  std::optional<V4l2CameraWatch> m_cameraWatch;
  std::future<std::vector<std::string>> m_cameraScan;
  // Next scan start or completion check; empty while idle so the camera never wakes the loop.
  std::optional<std::chrono::steady_clock::time_point> m_cameraScanAt;
  // Set when the camera nodes changed during an in-flight scan, whose result may be stale.
  bool m_cameraRescan = false;
  ChangeCallback m_changeCallback;
  VolumePreviewCallback m_volumePreviewCallback;
  WirePlumberMixer* m_wpMixer = nullptr;
  std::uint64_t m_changeSerial = 0;

  void emitChanged();
};

namespace noctalia::platform {

  template <typename T>
  concept AudioServiceBackend = requires(
      T& mutSvc, const T& constSvc, std::uint32_t id, float volume, bool muted, IpcService& ipc,
      const ConfigService& config, WirePlumberMixer* mixer
  ) {
    { T::kSupported } -> std::convertible_to<bool>;
    { mutSvc.setChangeCallback(std::function<void()>{}) } -> std::same_as<void>;
    { mutSvc.setVolumePreviewCallback(std::function<void(bool, std::uint32_t, float, bool)>{}) } -> std::same_as<void>;
    { mutSvc.setWirePlumberMixer(mixer) } -> std::same_as<void>;
    { constSvc.fd() } -> std::convertible_to<int>;
    { constSvc.cameraFd() } -> std::convertible_to<int>;
    { constSvc.pollTimeoutMs() } -> std::convertible_to<int>;
    { mutSvc.dispatch() } -> std::same_as<void>;
    { mutSvc.dispatchCamera() } -> std::same_as<void>;
    { constSvc.coreHandle() } -> std::same_as<pw_core*>;
    { constSvc.loop() } -> std::same_as<pw_loop*>;
    { constSvc.serverSupportsPassiveFollow() } -> std::same_as<bool>;
    { constSvc.hasConnected() } -> std::same_as<bool>;
    { constSvc.state() } -> std::same_as<const AudioState&>;
    { constSvc.privacyState() } -> std::same_as<const PrivacyState&>;
    { constSvc.defaultSink() } -> std::same_as<const AudioNode*>;
    { constSvc.defaultSource() } -> std::same_as<const AudioNode*>;
    { mutSvc.setSinkVolume(id, volume) } -> std::same_as<void>;
    { mutSvc.setSinkMuted(id, muted) } -> std::same_as<void>;
    { mutSvc.setDefaultSink(id) } -> std::same_as<void>;
    { mutSvc.setSourceVolume(id, volume) } -> std::same_as<void>;
    { mutSvc.setSourceMuted(id, muted) } -> std::same_as<void>;
    { mutSvc.setDefaultSource(id) } -> std::same_as<void>;
    { mutSvc.setVolume(volume) } -> std::same_as<void>;
    { mutSvc.setMuted(muted) } -> std::same_as<void>;
    { mutSvc.setMicVolume(volume) } -> std::same_as<void>;
    { mutSvc.setMicMuted(muted) } -> std::same_as<void>;
    { constSvc.emitVolumePreview(muted, id, volume) } -> std::same_as<void>;
    { mutSvc.setProgramOutputVolume(id, volume) } -> std::same_as<void>;
    { mutSvc.setProgramOutputMuted(id, muted) } -> std::same_as<void>;
    { mutSvc.moveProgramOutput(id, id) } -> std::same_as<void>;
    { mutSvc.setApplicationVolumeSinks(std::vector<std::string>{}) } -> std::same_as<void>;
    { mutSvc.registerIpc(ipc, config) } -> std::same_as<void>;
    { constSvc.changeSerial() } -> std::convertible_to<std::uint64_t>;
    { mutSvc.onMixerVolumeChanged(id, volume, muted) } -> std::same_as<void>;
  };

} // namespace noctalia::platform

static_assert(noctalia::platform::AudioServiceBackend<NOCTALIA_AUDIO_SERVICE_IMPL>);

class PipeWireService final : public noctalia::platform::ServiceShell<NOCTALIA_AUDIO_SERVICE_IMPL> {};
