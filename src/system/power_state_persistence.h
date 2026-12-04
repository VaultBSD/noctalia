#pragma once

#include "dbus/power/power_profiles_types.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

/// Persists Noctalia-initiated power profile and charge limit preferences in StateStore and
/// restores them once per daemon startup without overriding later external changes.
class PowerStatePersistence {
public:
  static constexpr std::string_view kStateOwner = "power";
  static constexpr std::string_view kProfileKey = "profile";
  static constexpr std::string_view kChargeEndThresholdKey = "charge_end_threshold";

  struct Actions {
    std::function<std::optional<std::string>()> readSavedProfile;
    std::function<void(std::string_view)> writeSavedProfile;
    std::function<std::optional<std::int64_t>()> readSavedChargeEndThreshold;
    std::function<void(std::int64_t)> writeSavedChargeEndThreshold;
    std::function<bool(std::string_view)> applyProfile;
    std::function<bool(std::uint32_t)> applyChargeEndThreshold;
  };

  explicit PowerStatePersistence(Actions actions);

  void onPowerProfilesChanged(
      const PowerProfilesState& state, PowerProfilesChangeOrigin origin, bool hasStateSnapshot,
      const PowerChargeLimitState& chargeLimit, bool chargeLimitSupported
  );
  void onChargeLimitChanged(std::uint32_t endThreshold);

  bool restoredPowerProfile() const noexcept { return m_restoredPowerProfile; }
  bool restoredChargeLimit() const noexcept { return m_restoredChargeLimit; }

private:
  Actions m_actions;
  bool m_restoredPowerProfile = false;
  bool m_restoredChargeLimit = false;
};
