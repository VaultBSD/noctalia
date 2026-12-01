#pragma once

#include "core/platform_backends.h"
#include "core/platform_service.h"
#include "dbus/power/power_profiles_types.h"
#include "dbus/power/upower_power_profiles_impl.h"
#include "platform/freebsd/freebsd_power_profiles_impl.h"
#include "platform/freebsd/freebsd_power_profiles_stub.h"

#include <concepts>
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

namespace noctalia::platform {

  template <typename T>
  concept PowerProfilesBackend = requires(T& svc, const T& constSvc, SystemBus& bus, IpcService& ipc) {
    { T::kSupported } -> std::convertible_to<bool>;
    { T::kChargeLimitSupported } -> std::convertible_to<bool>;
    requires std::constructible_from<T, SystemBus&>;
    { svc.setChangeCallback(typename T::ChangeCallback{}) } -> std::same_as<void>;
    { svc.refresh() } -> std::same_as<void>;
    { constSvc.hasStateSnapshot() } -> std::same_as<bool>;
    { constSvc.state() } -> std::same_as<const PowerProfilesState&>;
    { constSvc.activeProfile() } -> std::same_as<const std::string&>;
    { constSvc.profiles() } -> std::same_as<const std::vector<std::string>&>;
    { constSvc.chargeLimit() } -> std::same_as<const PowerChargeLimitState&>;
    { svc.setActiveProfile(std::string_view{}) } -> std::same_as<bool>;
    { svc.cycleActiveProfile(1) } -> std::same_as<bool>;
    { svc.setChargeEndThreshold(std::uint32_t{}) } -> std::same_as<bool>;
    { svc.registerIpc(ipc, typename T::StateFeedbackCallback{}) } -> std::same_as<void>;
  };

} // namespace noctalia::platform

static_assert(noctalia::platform::PowerProfilesBackend<NOCTALIA_POWER_PROFILES_IMPL>);

class PowerProfilesService final : public noctalia::platform::ServiceShell<NOCTALIA_POWER_PROFILES_IMPL> {
public:
  using Base = noctalia::platform::ServiceShell<NOCTALIA_POWER_PROFILES_IMPL>;
  using Base::Base;
};
