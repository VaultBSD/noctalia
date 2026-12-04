#pragma once

#include "dbus/power/power_profiles_types.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class SystemBus;
class IpcService;

namespace sdbus {
  class IProxy;
}

class UpowerPowerProfilesImpl {
public:
  using ChangeCallback = std::function<void(const PowerProfilesState&, PowerProfilesChangeOrigin)>;
  using ChargeLimitChangeCallback = std::function<void(std::uint32_t endThreshold)>;
  using StateFeedbackCallback = std::function<void(std::string_view profile)>;

  static constexpr bool kSupported = true;
  static constexpr bool kChargeLimitSupported = false;

  explicit UpowerPowerProfilesImpl(SystemBus& bus);
  virtual ~UpowerPowerProfilesImpl();

  UpowerPowerProfilesImpl(const UpowerPowerProfilesImpl&) = delete;
  UpowerPowerProfilesImpl& operator=(const UpowerPowerProfilesImpl&) = delete;
  UpowerPowerProfilesImpl(UpowerPowerProfilesImpl&&) = delete;
  UpowerPowerProfilesImpl& operator=(UpowerPowerProfilesImpl&&) = delete;

  void setChangeCallback(ChangeCallback callback);
  void setChargeLimitChangeCallback(ChargeLimitChangeCallback callback);
  virtual void refresh();

  bool hasStateSnapshot() const noexcept { return m_hasStateSnapshot; }
  const PowerProfilesState& state() const noexcept { return m_state; }
  const std::string& activeProfile() const noexcept { return m_state.activeProfile; }
  const std::vector<std::string>& profiles() const noexcept { return m_state.profiles; }
  const PowerChargeLimitState& chargeLimit() const noexcept {
    static const PowerChargeLimitState kEmpty{};
    return kEmpty;
  }

  [[nodiscard]] bool setActiveProfile(std::string_view profile);
  /// Step through profiles in canonical power order, wrapping at the ends.
  /// direction >= 0 moves toward performance, direction < 0 toward power-saver.
  /// Returns false when no active profile is known and UPower returned no profile list,
  /// or when the D-Bus set dispatch fails synchronously.
  [[nodiscard]] bool cycleActiveProfile(int direction = 1);
  [[nodiscard]] bool setChargeEndThreshold(std::uint32_t /*percent*/) { return false; }

  void registerIpc(IpcService& ipc, const StateFeedbackCallback& stateFeedback = {});

protected:
  SystemBus& systemBus() noexcept { return m_bus; }
  void notifyStateChanged();
  void notifyChargeLimitChanged(std::uint32_t endThreshold);

private:
  void refreshProfiles();
  [[nodiscard]] PowerProfilesChangeOrigin consumeActiveProfileChangeOrigin(std::string_view profile);
  void emitChangedIfNeeded(PowerProfilesState next, bool stateSnapshot);

  SystemBus& m_bus;
  std::unique_ptr<sdbus::IProxy> m_proxy;
  std::shared_ptr<int> m_lifetimeToken = std::make_shared<int>(0);
  PowerProfilesState m_state;
  std::optional<std::string> m_pendingLocalActiveProfile;
  ChangeCallback m_changeCallback;
  ChargeLimitChangeCallback m_chargeLimitChangeCallback;
  bool m_hasStateSnapshot = false;
  bool m_refreshInFlight = false;
  bool m_refreshQueued = false;
};
