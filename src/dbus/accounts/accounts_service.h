#pragma once

#include "core/platform_backends.h"
#include "core/platform_service.h"
#include "platform/freebsd/freebsd_accounts_impl.h"

#include <concepts>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <sys/types.h>

class SystemBus;

namespace sdbus {
  class IProxy;
}

namespace noctalia::platform {

  template <typename T>
  concept AccountsBackend = requires(T& svc, const T& constSvc, SystemBus& bus) {
    { T::kSupported } -> std::convertible_to<bool>;
    requires std::constructible_from<T, SystemBus&>;
    { svc.setChangeCallback(typename T::ChangeCallback{}) } -> std::same_as<void>;
    { constSvc.sessionUid() } -> std::same_as<uid_t>;
    { constSvc.iconFile() } -> std::same_as<const std::string&>;
    { svc.setIconFile(std::string_view{}) } -> std::same_as<bool>;
  };

} // namespace noctalia::platform

class FreedesktopAccountsImpl {
public:
  using ChangeCallback = std::function<void()>;

  static constexpr bool kSupported = true;

  explicit FreedesktopAccountsImpl(SystemBus& bus);

  void setChangeCallback(ChangeCallback callback);

  uid_t sessionUid() const noexcept { return m_sessionUid; }
  const std::string& iconFile() const noexcept { return m_iconFile; }

  [[nodiscard]] bool setIconFile(std::string_view filename);

private:
  void readIconFile();
  void emitChangedIfNeeded(std::string_view nextIconFile);

  SystemBus& m_bus;
  std::unique_ptr<sdbus::IProxy> m_accountsProxy;
  std::unique_ptr<sdbus::IProxy> m_userProxy;
  uid_t m_sessionUid = 0;
  std::string m_iconFile;
  ChangeCallback m_changeCallback;
};

static_assert(noctalia::platform::AccountsBackend<NOCTALIA_ACCOUNTS_IMPL>);

class AccountsService final : public noctalia::platform::ServiceShell<NOCTALIA_ACCOUNTS_IMPL> {
public:
  using Base = noctalia::platform::ServiceShell<NOCTALIA_ACCOUNTS_IMPL>;
  using Base::Base;
};
