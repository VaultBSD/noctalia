#include "system/power_state_persistence.h"

#include <algorithm>
#include <utility>

PowerStatePersistence::PowerStatePersistence(Actions actions) : m_actions(std::move(actions)) {}

void PowerStatePersistence::onPowerProfilesChanged(
    const PowerProfilesState& state, PowerProfilesChangeOrigin origin, bool hasStateSnapshot,
    const PowerChargeLimitState& chargeLimit, bool chargeLimitSupported
) {
  if (origin == PowerProfilesChangeOrigin::Noctalia && !state.activeProfile.empty() && m_actions.writeSavedProfile) {
    m_actions.writeSavedProfile(state.activeProfile);
  }

  if (!m_restoredPowerProfile && hasStateSnapshot && !state.profiles.empty()) {
    m_restoredPowerProfile = true;
    const auto saved = m_actions.readSavedProfile ? m_actions.readSavedProfile() : std::nullopt;
    if (saved.has_value()
        && !saved->empty()
        && std::ranges::contains(state.profiles, *saved)
        && *saved != state.activeProfile
        && m_actions.applyProfile) {
      (void)m_actions.applyProfile(*saved);
    }
  }

  if (chargeLimitSupported && !m_restoredChargeLimit && chargeLimit.supported) {
    m_restoredChargeLimit = true;
    const auto saved = m_actions.readSavedChargeEndThreshold ? m_actions.readSavedChargeEndThreshold() : std::nullopt;
    if (saved.has_value()
        && *saved >= static_cast<std::int64_t>(chargeLimit.minEndThreshold)
        && *saved <= static_cast<std::int64_t>(chargeLimit.maxEndThreshold)) {
      const auto target = static_cast<std::uint32_t>(*saved);
      if (target != chargeLimit.endThreshold && m_actions.applyChargeEndThreshold) {
        (void)m_actions.applyChargeEndThreshold(target);
      }
    }
  }
}

void PowerStatePersistence::onChargeLimitChanged(std::uint32_t endThreshold) {
  if (m_actions.writeSavedChargeEndThreshold) {
    m_actions.writeSavedChargeEndThreshold(static_cast<std::int64_t>(endThreshold));
  }
}
