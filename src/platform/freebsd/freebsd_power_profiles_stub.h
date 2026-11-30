#pragma once

#include "dbus/power/power_profiles_types.h"

#include <functional>
#include <string>
#include <string_view>
#include <vector>

class SystemBus;
class IpcService;

class FreebsdPowerProfilesStubImpl {
public:
  using ChangeCallback = std::function<void(const PowerProfilesState&, PowerProfilesChangeOrigin)>;
  using StateFeedbackCallback = std::function<void(std::string_view profile)>;

  static constexpr bool kSupported = false;

  explicit FreebsdPowerProfilesStubImpl(SystemBus& /*bus*/) {}

  void setChangeCallback(const ChangeCallback& /*callback*/) {}
  void refresh() {}

  bool hasStateSnapshot() const noexcept { return false; }
  const PowerProfilesState& state() const noexcept { return m_state; }
  const std::string& activeProfile() const noexcept { return m_state.activeProfile; }
  const std::vector<std::string>& profiles() const noexcept { return m_state.profiles; }

  [[nodiscard]] bool setActiveProfile(std::string_view /*profile*/) { return false; }
  [[nodiscard]] bool cycleActiveProfile(int /*direction*/ = 1) { return false; }

  void registerIpc(IpcService& /*ipc*/, const StateFeedbackCallback& /*stateFeedback*/ = {}) {}

private:
  PowerProfilesState m_state;
};
