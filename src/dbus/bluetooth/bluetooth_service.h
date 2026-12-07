#pragma once

#include "core/platform_backends.h"
#include "core/platform_service.h"
#include "core/timer_manager.h"
#include "dbus/bluetooth/bluetooth_types.h"
#include "platform/freebsd/freebsd_bluetooth_stub.h"

#include <concepts>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

class SystemBus;
class IpcService;
class UPowerService;

namespace noctalia::platform {

  template <typename T>
  concept BluetoothBackend =
      requires(T& svc, const T& constSvc, SystemBus& bus, UPowerService* upower, IpcService& ipc) {
        { T::kSupported } -> std::convertible_to<bool>;
        requires std::constructible_from<T, SystemBus&, UPowerService*>;
        { svc.setStateCallback(typename T::StateCallback{}) } -> std::same_as<void>;
        { svc.setDevicesCallback(typename T::DevicesCallback{}) } -> std::same_as<void>;
        { svc.refresh() } -> std::same_as<void>;
        { svc.registerIpc(ipc, typename T::StateFeedbackCallback{}) } -> std::same_as<void>;
        { constSvc.state() } -> std::same_as<const BluetoothState&>;
        { constSvc.hasStateSnapshot() } -> std::same_as<bool>;
        { constSvc.devices() } -> std::same_as<const std::vector<BluetoothDeviceInfo>&>;
        { svc.setPowered(false) } -> std::same_as<void>;
        { svc.setDiscoverable(false) } -> std::same_as<void>;
        { svc.setPairable(false) } -> std::same_as<void>;
        { svc.startDiscovery() } -> std::same_as<void>;
        { svc.stopDiscovery() } -> std::same_as<void>;
        { svc.connect(std::string{}) } -> std::same_as<bool>;
        { svc.disconnectDevice(std::string{}) } -> std::same_as<bool>;
        { svc.pair(std::string{}) } -> std::same_as<bool>;
        { svc.setTrusted(std::string{}, false) } -> std::same_as<void>;
        { svc.forget(std::string{}) } -> std::same_as<void>;
        { svc.setAudioProfile(std::string{}, std::string{}) } -> std::same_as<bool>;
        { svc.setAudioCodec(std::string{}, std::string{}, std::string{}) } -> std::same_as<bool>;
        { constSvc.audioControlFailureCount() } -> std::same_as<std::uint64_t>;
        { svc.refreshBatteryFromUPower() } -> std::same_as<void>;
        { svc.setConnectWhenEnabled(false) } -> std::same_as<void>;
        { svc.setConnectionNotifications(false) } -> std::same_as<void>;
      };

} // namespace noctalia::platform

class BluezBluetoothImpl {
public:
  using StateCallback = std::function<void(const BluetoothState&, BluetoothStateChangeOrigin)>;
  using DevicesCallback = std::function<void(const std::vector<BluetoothDeviceInfo>&)>;
  using StateFeedbackCallback = std::function<void(bool enabled)>;
  using BeforeAudioCodecSwitchCallback = std::function<void(const BluetoothDeviceInfo&)>;
  using AfterAudioCodecSwitchCallback = std::function<void(const BluetoothDeviceInfo&, bool ok)>;

  static constexpr bool kSupported = true;

  // upowerService may be null when UPower is unavailable; it must outlive this service.
  explicit BluezBluetoothImpl(SystemBus& bus, UPowerService* upowerService);
  ~BluezBluetoothImpl();

  BluezBluetoothImpl(const BluezBluetoothImpl&) = delete;
  BluezBluetoothImpl& operator=(const BluezBluetoothImpl&) = delete;

  void setStateCallback(StateCallback callback);
  void setDevicesCallback(DevicesCallback callback);
  void setBeforeAudioCodecSwitchCallback(BeforeAudioCodecSwitchCallback callback);
  void setAfterAudioCodecSwitchCallback(AfterAudioCodecSwitchCallback callback);
  void refresh();
  void registerIpc(IpcService& ipc, const StateFeedbackCallback& stateFeedback = {});

  const BluetoothState& state() const noexcept { return m_state; }
  bool hasStateSnapshot() const noexcept { return m_hasStateSnapshot; }
  const std::vector<BluetoothDeviceInfo>& devices() const noexcept { return m_devices; }

  void setPowered(bool enabled);
  void setDiscoverable(bool enabled);
  void setPairable(bool enabled);
  void startDiscovery();
  void stopDiscovery();

  bool connect(const std::string& devicePath);
  bool disconnectDevice(const std::string& devicePath);
  bool pair(const std::string& devicePath);
  void setTrusted(const std::string& devicePath, bool trusted);
  void forget(const std::string& devicePath);
  bool setAudioProfile(const std::string& devicePath, const std::string& profile);
  bool setAudioCodec(const std::string& devicePath, const std::string& codec, const std::string& quality);
  [[nodiscard]] std::uint64_t audioControlFailureCount() const noexcept { return m_audioControlFailureCount; }

  void refreshBatteryFromUPower();

  // [bluetooth].connect_when_enabled; disabling cancels a queued or running connect pass.
  void setConnectWhenEnabled(bool enabled);
  // [bluetooth].connection_notifications; when false, passive device connect/disconnect transitions
  // stay silent while explicit user-initiated connect failures still notify.
  void setConnectionNotifications(bool enabled);

private:
  struct Impl;
  friend struct Impl;

  BluetoothDeviceInfo* findDevice(const std::string& path);
  [[nodiscard]] BluetoothStateChangeOrigin consumePoweredChangeOrigin(bool powered);
  void emitState(BluetoothStateChangeOrigin origin = BluetoothStateChangeOrigin::External);
  void emitDevices();
  // Toasts a Connected transition unless it completes a device action the user started here.
  void notifyConnectionChange(const BluetoothDeviceInfo& dev);
  // Drops the device action entry once its reply shows the target state was reached (or never will be).
  void settleLocalDeviceRequest(const std::string& devicePath);

  /// One connect pass over paired, trusted, disconnected devices when the adapter comes up (power-on,
  /// startup, resume). Devices go one at a time, each after the previous Connect() replies: the
  /// controller pages serially, and parallel attempts hold off devices that reconnect on their own.
  void requestConnectPass();
  void cancelConnectPass();
  void startConnectPass();
  void connectNextQueued();
  // Calls onReply after the Connect() reply (success or error), not when dispatch fails.
  bool dispatchConnect(const std::string& devicePath, std::function<void()> onReply);
  bool dispatchPair(const std::string& devicePath);

  bool applyUPowerBattery();

  std::unique_ptr<Impl> m_impl;

  BluetoothState m_state;
  std::vector<BluetoothDeviceInfo> m_devices;
  std::optional<bool> m_pendingLocalPowered;
  std::uint64_t m_pendingPoweredRevision = 0;
  // Device path -> Connected value a user-started Connect/Disconnect/Pair/Forget is heading for. The
  // matching Connected transition consumes the entry so feedback for the user's own action stays quiet.
  std::unordered_map<std::string, bool> m_localDeviceRequests;
  Timer m_connectPassTimer;
  std::deque<std::string> m_connectQueue;
  std::uint64_t m_connectPassGeneration = 0;
  std::uint64_t m_audioControlFailureCount = 0;
  bool m_connectPassActive = false;
  bool m_connectWhenEnabled = false;
  bool m_connectionNotifications = false;
  bool m_hasStateSnapshot = false;
  StateCallback m_stateCallback;
  DevicesCallback m_devicesCallback;
  BeforeAudioCodecSwitchCallback m_beforeAudioCodecSwitchCallback;
  AfterAudioCodecSwitchCallback m_afterAudioCodecSwitchCallback;

  UPowerService* m_upowerService = nullptr;
};

static_assert(noctalia::platform::BluetoothBackend<NOCTALIA_BLUETOOTH_IMPL>);

class BluetoothService final : public noctalia::platform::ServiceShell<NOCTALIA_BLUETOOTH_IMPL> {
public:
  using Base = noctalia::platform::ServiceShell<NOCTALIA_BLUETOOTH_IMPL>;
  using Base::Base;
};
