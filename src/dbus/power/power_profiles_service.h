#pragma once

#include "core/platform_backends.h"
#include "core/platform_service.h"
#include "dbus/power/power_profiles_types.h"
#include "platform/freebsd/freebsd_power_profiles_stub.h"

#include <concepts>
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
    requires std::constructible_from<T, SystemBus&>;
    { svc.setChangeCallback(typename T::ChangeCallback{}) } -> std::same_as<void>;
    { svc.refresh() } -> std::same_as<void>;
    { constSvc.hasStateSnapshot() } -> std::same_as<bool>;
    { constSvc.state() } -> std::same_as<const PowerProfilesState&>;
    { constSvc.activeProfile() } -> std::same_as<const std::string&>;
    { constSvc.profiles() } -> std::same_as<const std::vector<std::string>&>;
    { svc.setActiveProfile(std::string_view{}) } -> std::same_as<bool>;
    { svc.cycleActiveProfile(1) } -> std::same_as<bool>;
    { svc.registerIpc(ipc, typename T::StateFeedbackCallback{}) } -> std::same_as<void>;
  };

} // namespace noctalia::platform

class UpowerPowerProfilesImpl {
public:
  using ChangeCallback = std::function<void(const PowerProfilesState&, PowerProfilesChangeOrigin)>;
  using StateFeedbackCallback = std::function<void(std::string_view profile)>;

  static constexpr bool kSupported = true;

  explicit UpowerPowerProfilesImpl(SystemBus& bus);
  ~UpowerPowerProfilesImpl();

  void setChangeCallback(ChangeCallback callback);
  void refresh();

  bool hasStateSnapshot() const noexcept { return m_hasStateSnapshot; }
  const PowerProfilesState& state() const noexcept { return m_state; }
  const std::string& activeProfile() const noexcept { return m_state.activeProfile; }
  const std::vector<std::string>& profiles() const noexcept { return m_state.profiles; }

  [[nodiscard]] bool setActiveProfile(std::string_view profile);
  /// Step through profiles in canonical power order, wrapping at the ends.
  /// direction >= 0 moves toward performance, direction < 0 toward power-saver.
  /// Returns false when no active profile is known and UPower returned no profile list,
  /// or when the D-Bus set dispatch fails synchronously.
  [[nodiscard]] bool cycleActiveProfile(int direction = 1);

  void registerIpc(IpcService& ipc, const StateFeedbackCallback& stateFeedback = {});

private:
  [[nodiscard]] PowerProfilesChangeOrigin consumeActiveProfileChangeOrigin(std::string_view profile);
  void emitChangedIfNeeded(PowerProfilesState next, bool stateSnapshot);

  SystemBus& m_bus;
  std::unique_ptr<sdbus::IProxy> m_proxy;
  std::shared_ptr<int> m_lifetimeToken = std::make_shared<int>(0);
  PowerProfilesState m_state;
  std::optional<std::string> m_pendingLocalActiveProfile;
  ChangeCallback m_changeCallback;
  bool m_hasStateSnapshot = false;
  bool m_refreshInFlight = false;
  bool m_refreshQueued = false;
};

static_assert(noctalia::platform::PowerProfilesBackend<NOCTALIA_POWER_PROFILES_IMPL>);

class PowerProfilesService final : public noctalia::platform::ServiceShell<NOCTALIA_POWER_PROFILES_IMPL> {
public:
  using Base = noctalia::platform::ServiceShell<NOCTALIA_POWER_PROFILES_IMPL>;
  using Base::Base;
};
