#pragma once

#include "core/platform_backends.h"
#include "core/platform_service.h"
#include "platform/freebsd/freebsd_logind_stub.h"

#include <concepts>
#include <functional>
#include <memory>

class SystemBus;

namespace sdbus {
  class IProxy;
}

namespace noctalia::platform {

  template <typename T>
  concept LogindBackend = requires(T& svc, const T& constSvc, SystemBus& bus) {
    { T::kSupported } -> std::convertible_to<bool>;
    requires std::constructible_from<T, SystemBus&>;
    { svc.setPrepareForSleepCallback(typename T::PrepareForSleepCallback{}) } -> std::same_as<void>;
    { svc.setLockCallback(typename T::SessionLockCallback{}) } -> std::same_as<void>;
    { svc.setUnlockCallback(typename T::SessionLockCallback{}) } -> std::same_as<void>;
    { svc.setSessionLockIntegrationEnabled(false) } -> std::same_as<void>;
    { svc.setLockBeforeSuspendEnabled(false) } -> std::same_as<void>;
    { svc.setSessionLockedHint(false) } -> std::same_as<void>;
    { constSvc.supportsIdleInhibit() } -> std::same_as<bool>;
    { constSvc.hasIdleInhibit() } -> std::same_as<bool>;
    { svc.acquireIdleInhibit() } -> std::same_as<bool>;
    { svc.releaseIdleInhibit() } -> std::same_as<void>;
    { svc.acquireSleepDelayInhibit() } -> std::same_as<bool>;
    { svc.releaseSleepDelayInhibit() } -> std::same_as<void>;
  };

} // namespace noctalia::platform

class SystemdLogindImpl {
public:
  using PrepareForSleepCallback = std::function<void(bool sleeping)>;
  using SessionLockCallback = std::function<void()>;

  static constexpr bool kSupported = true;

  explicit SystemdLogindImpl(SystemBus& bus);
  ~SystemdLogindImpl();

  void setPrepareForSleepCallback(PrepareForSleepCallback callback);
  void setLockCallback(SessionLockCallback callback);
  void setUnlockCallback(SessionLockCallback callback);

  void setSessionLockIntegrationEnabled(bool enabled);
  // Sleep-delay inhibit for lock-before-suspend. Released when session lock integration is off.
  void setLockBeforeSuspendEnabled(bool enabled);
  void setSessionLockedHint(bool locked);

  bool supportsIdleInhibit() const noexcept;
  bool hasIdleInhibit() const noexcept;
  bool acquireIdleInhibit();
  void releaseIdleInhibit();

  bool acquireSleepDelayInhibit();
  void releaseSleepDelayInhibit();

private:
  void ensureSessionLockMonitor();

  SystemBus& m_bus;
  std::unique_ptr<sdbus::IProxy> m_managerProxy;
  std::unique_ptr<sdbus::IProxy> m_sessionProxy;
  bool m_sessionLockIntegrationEnabled = false;
  PrepareForSleepCallback m_prepareForSleepCallback;
  SessionLockCallback m_lockCallback;
  SessionLockCallback m_unlockCallback;
  int m_idleInhibitFd = -1;
  int m_sleepDelayInhibitFd = -1;
};

static_assert(noctalia::platform::LogindBackend<NOCTALIA_LOGIND_IMPL>);

class LogindService final : public noctalia::platform::ServiceShell<NOCTALIA_LOGIND_IMPL> {
public:
  using Base = noctalia::platform::ServiceShell<NOCTALIA_LOGIND_IMPL>;
  using Base::Base;
};
