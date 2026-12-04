#include "platform/freebsd/freebsd_power_profiles_impl.h"

#include "core/log.h"
#include "dbus/system_bus.h"
#include "util/string_utils.h"

#include <algorithm>
#include <optional>
#include <sdbus-c++/IProxy.h>
#include <sdbus-c++/Types.h>
#include <vector>

namespace {

  constexpr Logger kLog("power");

  constexpr auto kPowerProfilesBusName = "org.freedesktop.UPower.PowerProfiles";
  constexpr auto kPowerProfilesObjectPath = "/org/freedesktop/UPower/PowerProfiles";
  constexpr auto kChargeLimitInterface = "org.vaultbsd.BsdUPower.ChargeLimit";
  constexpr auto kPropertiesInterface = "org.freedesktop.DBus.Properties";
  using VariantMap = std::map<std::string, sdbus::Variant>;

  template <typename T> std::optional<T> optionalProperty(const VariantMap& properties, std::string_view name) {
    const auto it = properties.find(std::string{name});
    if (it == properties.end()) {
      return std::nullopt;
    }
    try {
      return it->second.get<T>();
    } catch (const sdbus::Error&) {
      return std::nullopt;
    }
  }

  bool isAuthorizationError(const sdbus::Error& error) {
    const auto& name = error.getName();
    if (name == sdbus::Error::Name{"org.freedesktop.DBus.Error.AccessDenied"}
        || name == sdbus::Error::Name{"org.freedesktop.PolicyKit1.Error.NotAuthorized"}) {
      return true;
    }
    const std::string lower = StringUtils::toLower(error.what());
    return lower.contains("access denied") || lower.contains("not authorized") || lower.contains("authorization");
  }

  bool isTimeoutError(const sdbus::Error& error) {
    const auto& name = error.getName();
    return name == sdbus::Error::Name{"org.freedesktop.DBus.Error.NoReply"}
    || name == sdbus::Error::Name{"org.freedesktop.DBus.Error.Timeout"}
    || name == sdbus::Error::Name{"org.freedesktop.DBus.Error.TimedOut"};
  }

  bool hasRelevantChargeLimitProperty(const VariantMap& changed, const std::vector<std::string>& invalidated) {
    return changed.contains("Supported")
        || changed.contains("EndThreshold")
        || changed.contains("MinEndThreshold")
        || changed.contains("MaxEndThreshold")
        || std::ranges::contains(invalidated, "Supported")
        || std::ranges::contains(invalidated, "EndThreshold")
        || std::ranges::contains(invalidated, "MinEndThreshold")
        || std::ranges::contains(invalidated, "MaxEndThreshold");
  }

} // namespace

FreebsdPowerProfilesImpl::FreebsdPowerProfilesImpl(SystemBus& bus) : UpowerPowerProfilesImpl(bus) {
  // Use a separate proxy so PropertiesChanged subscription does not collide with UpowerPowerProfilesImpl::m_proxy.
  m_chargeLimitProxy = sdbus::createProxy(
      systemBus().connection(), sdbus::ServiceName{kPowerProfilesBusName}, sdbus::ObjectPath{kPowerProfilesObjectPath}
  );

  const std::weak_ptr<int> lifetimeToken = m_chargeLimitLifetimeToken;
  m_chargeLimitProxy->uponSignal("PropertiesChanged")
      .onInterface(kPropertiesInterface)
      .call([this, lifetimeToken](
                const std::string& interfaceName, const VariantMap& changedProperties,
                const std::vector<std::string>& invalidatedProperties
            ) {
        if (lifetimeToken.expired()) {
          return;
        }
        if (interfaceName != kChargeLimitInterface) {
          return;
        }
        if (hasRelevantChargeLimitProperty(changedProperties, invalidatedProperties)) {
          refreshChargeLimit();
        }
      });

  refreshChargeLimit();
}

FreebsdPowerProfilesImpl::~FreebsdPowerProfilesImpl() {
  m_chargeLimitLifetimeToken.reset();
  m_chargeLimitProxy.reset();
}

void FreebsdPowerProfilesImpl::refresh() {
  UpowerPowerProfilesImpl::refresh();
  refreshChargeLimit();
}

PowerChargeLimitState FreebsdPowerProfilesImpl::decodeChargeLimitProperties(
    const VariantMap& properties, const PowerChargeLimitState& previous
) {
  PowerChargeLimitState next;
  next.requestPending = previous.requestPending;
  next.operationError = previous.operationError;

  const bool supported = optionalProperty<bool>(properties, "Supported").value_or(false);
  if (!supported) {
    next.operationError = PowerChargeLimitError::None;
    return next;
  }

  const std::uint32_t minEnd = optionalProperty<std::uint32_t>(properties, "MinEndThreshold").value_or(40U);
  const std::uint32_t maxEnd = optionalProperty<std::uint32_t>(properties, "MaxEndThreshold").value_or(100U);
  if (minEnd > maxEnd || maxEnd > 100U) {
    next.operationError = PowerChargeLimitError::None;
    return next;
  }

  const std::optional<std::uint32_t> rawEnd = optionalProperty<std::uint32_t>(properties, "EndThreshold");
  if (!rawEnd.has_value() || *rawEnd > 100U) {
    next.operationError = PowerChargeLimitError::None;
    return next;
  }

  next.supported = true;
  next.minEndThreshold = minEnd;
  next.maxEndThreshold = maxEnd;
  next.endThreshold = std::clamp(*rawEnd, minEnd, maxEnd);
  if (!previous.requestPending && next.endThreshold != previous.endThreshold) {
    next.operationError = PowerChargeLimitError::None;
  }
  return next;
}

void FreebsdPowerProfilesImpl::refreshChargeLimit() {
  if (m_chargeLimitRefreshInFlight) {
    m_chargeLimitRefreshQueued = true;
    return;
  }

  m_chargeLimitRefreshInFlight = true;
  const std::weak_ptr<int> lifetimeToken = m_chargeLimitLifetimeToken;

  try {
    m_chargeLimitProxy->callMethodAsync("GetAll")
        .onInterface(kPropertiesInterface)
        .withArguments(std::string{kChargeLimitInterface})
        .uponReplyInvoke([this, lifetimeToken](std::optional<sdbus::Error> err, const VariantMap& properties) {
          if (lifetimeToken.expired()) {
            return;
          }

          if (err.has_value()) {
            kLog.debug("bsdupowerd charge limit refresh unavailable: {}", err->what());
            if (!m_chargeLimit.supported && isTimeoutError(*err) && m_consecutiveTimeouts < kMaxConsecutiveTimeouts) {
              ++m_consecutiveTimeouts;
              m_chargeLimitRefreshQueued = true;
            } else {
              m_consecutiveTimeouts = 0U;
              if (!m_chargeLimit.requestPending) {
                PowerChargeLimitState unsupported;
                unsupported.operationError = m_chargeLimit.operationError;
                applyChargeLimitState(unsupported);
              }
            }
          } else {
            m_consecutiveTimeouts = 0U;
            applyChargeLimitState(decodeChargeLimitProperties(properties, m_chargeLimit));
          }

          m_chargeLimitRefreshInFlight = false;
          if (m_chargeLimitRefreshQueued) {
            m_chargeLimitRefreshQueued = false;
            refreshChargeLimit();
          }
        });
  } catch (const sdbus::Error& e) {
    kLog.debug("bsdupowerd charge limit refresh dispatch failed: {}", e.what());
    m_chargeLimitRefreshInFlight = false;
    if (m_chargeLimitRefreshQueued) {
      m_chargeLimitRefreshQueued = false;
      refreshChargeLimit();
    }
  }
}

bool FreebsdPowerProfilesImpl::setChargeEndThreshold(std::uint32_t percent) {
  if (!m_chargeLimit.supported
      || m_chargeLimit.requestPending
      || percent < m_chargeLimit.minEndThreshold
      || percent > m_chargeLimit.maxEndThreshold) {
    return false;
  }

  PowerChargeLimitState pending = m_chargeLimit;
  pending.requestPending = true;
  pending.operationError = PowerChargeLimitError::None;
  applyChargeLimitState(pending);

  const std::weak_ptr<int> lifetimeToken = m_chargeLimitLifetimeToken;
  try {
    m_chargeLimitProxy->setPropertyAsync("EndThreshold")
        .onInterface(kChargeLimitInterface)
        .toValue(percent)
        .uponReplyInvoke([this, lifetimeToken, percent](std::optional<sdbus::Error> err) {
          if (lifetimeToken.expired()) {
            return;
          }

          PowerChargeLimitState next = m_chargeLimit;
          next.requestPending = false;
          if (err.has_value()) {
            kLog.warn("charge limit change failed end={} err={}", percent, err->what());
            next.operationError =
                isAuthorizationError(*err) ? PowerChargeLimitError::PermissionDenied : PowerChargeLimitError::Failed;
            applyChargeLimitState(next);
          } else {
            next.endThreshold = percent;
            next.operationError = PowerChargeLimitError::None;
            applyChargeLimitState(next);
            notifyChargeLimitChanged(percent);
          }
          refreshChargeLimit();
        });
  } catch (const sdbus::Error& e) {
    kLog.warn("charge limit change dispatch failed end={} err={}", percent, e.what());
    PowerChargeLimitState failed = m_chargeLimit;
    failed.requestPending = false;
    failed.operationError = PowerChargeLimitError::Failed;
    applyChargeLimitState(failed);
    return false;
  }

  return true;
}

void FreebsdPowerProfilesImpl::applyChargeLimitState(PowerChargeLimitState next) {
  if (next == m_chargeLimit) {
    return;
  }
  m_chargeLimit = next;
  notifyStateChanged();
}
