#pragma once

#include "dbus/bluetooth/bluetooth_types.h"

#include <functional>
#include <string>
#include <vector>

class SystemBus;
class IpcService;
class UPowerService;

class FreebsdBluetoothStubImpl {
public:
  using StateCallback = std::function<void(const BluetoothState&, BluetoothStateChangeOrigin)>;
  using DevicesCallback = std::function<void(const std::vector<BluetoothDeviceInfo>&)>;
  using StateFeedbackCallback = std::function<void(bool enabled)>;
  using BeforeAudioCodecSwitchCallback = std::function<void(const BluetoothDeviceInfo&)>;
  using AfterAudioCodecSwitchCallback = std::function<void(const BluetoothDeviceInfo&, bool ok)>;

  static constexpr bool kSupported = false;

  explicit FreebsdBluetoothStubImpl(SystemBus& /*bus*/, UPowerService* /*upowerService*/) {}

  void setStateCallback(const StateCallback& /*callback*/) {}
  void setDevicesCallback(const DevicesCallback& /*callback*/) {}
  void setBeforeAudioCodecSwitchCallback(const BeforeAudioCodecSwitchCallback& /*callback*/) {}
  void setAfterAudioCodecSwitchCallback(const AfterAudioCodecSwitchCallback& /*callback*/) {}
  void refresh() {}
  void registerIpc(IpcService& /*ipc*/, const StateFeedbackCallback& /*stateFeedback*/ = {}) {}

  const BluetoothState& state() const noexcept { return m_state; }
  bool hasStateSnapshot() const noexcept { return false; }
  const std::vector<BluetoothDeviceInfo>& devices() const noexcept { return m_devices; }

  void setPowered(bool /*enabled*/) {}
  void setDiscoverable(bool /*enabled*/) {}
  void setPairable(bool /*enabled*/) {}
  void startDiscovery() {}
  void stopDiscovery() {}

  bool connect(const std::string& /*devicePath*/) { return false; }
  bool disconnectDevice(const std::string& /*devicePath*/) { return false; }
  bool pair(const std::string& /*devicePath*/) { return false; }
  void setTrusted(const std::string& /*devicePath*/, bool /*trusted*/) {}
  void forget(const std::string& /*devicePath*/) {}
  bool setAudioProfile(const std::string& /*devicePath*/, const std::string& /*profile*/) { return false; }
  bool setAudioCodec(const std::string& /*devicePath*/, const std::string& /*codec*/, const std::string& /*quality*/) {
    return false;
  }
  std::uint64_t audioControlFailureCount() const noexcept { return 0; }

  void refreshBatteryFromUPower() {}

  void setConnectWhenEnabled(bool /*enabled*/) {}
  void setConnectionNotifications(bool /*enabled*/) {}

private:
  BluetoothState m_state;
  std::vector<BluetoothDeviceInfo> m_devices;
};
