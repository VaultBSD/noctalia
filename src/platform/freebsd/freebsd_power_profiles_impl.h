#pragma once

#include "dbus/power/upower_power_profiles_impl.h"

#include <cstdint>
#include <map>
#include <memory>
#include <string>

namespace sdbus {
  class IProxy;
  class Variant;
} // namespace sdbus

/// FreeBSD power-profiles backend extending UPower PowerProfiles with bsdupowerd's ChargeLimit interface.
class FreebsdPowerProfilesImpl : public UpowerPowerProfilesImpl {
public:
  static constexpr bool kSupported = true;
  static constexpr bool kChargeLimitSupported = true;

  explicit FreebsdPowerProfilesImpl(SystemBus& bus);
  ~FreebsdPowerProfilesImpl() override;

  FreebsdPowerProfilesImpl(const FreebsdPowerProfilesImpl&) = delete;
  FreebsdPowerProfilesImpl& operator=(const FreebsdPowerProfilesImpl&) = delete;
  FreebsdPowerProfilesImpl(FreebsdPowerProfilesImpl&&) = delete;
  FreebsdPowerProfilesImpl& operator=(FreebsdPowerProfilesImpl&&) = delete;

  void refresh() override;

  const PowerChargeLimitState& chargeLimit() const noexcept { return m_chargeLimit; }
  [[nodiscard]] bool setChargeEndThreshold(std::uint32_t percent);

  static PowerChargeLimitState decodeChargeLimitProperties(
      const std::map<std::string, sdbus::Variant>& properties, const PowerChargeLimitState& previous = {}
  );

private:
  static constexpr unsigned kMaxConsecutiveTimeouts = 2U;

  void refreshChargeLimit();
  void applyChargeLimitState(PowerChargeLimitState next);

  // Declare the token after m_chargeLimitProxy so proxy destruction happens before
  // invalidating m_chargeLimitLifetimeToken in reverse-declaration teardown order.
  std::unique_ptr<sdbus::IProxy> m_chargeLimitProxy;
  std::shared_ptr<int> m_chargeLimitLifetimeToken = std::make_shared<int>(0);
  PowerChargeLimitState m_chargeLimit;
  bool m_chargeLimitRefreshInFlight = false;
  bool m_chargeLimitRefreshQueued = false;
  unsigned m_consecutiveTimeouts = 0U;
};
