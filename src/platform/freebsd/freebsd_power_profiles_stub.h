#pragma once

#include "dbus/power/power_profiles_types.h"

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

class SystemBus;
class IpcService;

class FreebsdPowerProfilesStubImpl {
public:
  using ChangeCallback = std::function<void(const PowerProfilesState&, PowerProfilesChangeOrigin)>;
  using ChargeLimitChangeCallback = std::function<void(std::uint32_t endThreshold)>;
  using StateFeedbackCallback = std::function<void(std::string_view profile)>;

  static constexpr bool kSupported = false;
  static constexpr bool kChargeLimitSupported = false;

  explicit FreebsdPowerProfilesStubImpl(SystemBus& /*bus*/) {}

  void setChangeCallback(const ChangeCallback& /*callback*/) {}
  void setChargeLimitChangeCallback(const ChargeLimitChangeCallback& /*callback*/) {}
  void refresh() {}

  bool hasStateSnapshot() const noexcept { return false; }
  const PowerProfilesState& state() const noexcept { return m_state; }
  const std::string& activeProfile() const noexcept { return m_state.activeProfile; }
  const std::vector<std::string>& profiles() const noexcept { return m_state.profiles; }
  const PowerChargeLimitState& chargeLimit() const noexcept { return m_chargeLimit; }

  [[nodiscard]] bool setActiveProfile(std::string_view /*profile*/) { return false; }
  [[nodiscard]] bool cycleActiveProfile(int /*direction*/ = 1) { return false; }
  [[nodiscard]] bool setChargeEndThreshold(std::uint32_t /*percent*/) { return false; }

  void registerIpc(IpcService& /*ipc*/, const StateFeedbackCallback& /*stateFeedback*/ = {}) {}

private:
  PowerProfilesState m_state;
  PowerChargeLimitState m_chargeLimit;
};
