#pragma once

#include "core/platform_backends.h"
#include "core/platform_service.h"
#include "dbus/modem/modem_types.h"
#include "platform/freebsd/freebsd_modem_stub.h"

#include <concepts>
#include <functional>
#include <memory>
#include <string>
#include <vector>

class SystemBus;

namespace noctalia::platform {

  template <typename T>
  concept ModemBackend = requires(T& svc, const T& constSvc, SystemBus& bus) {
    { T::kSupported } -> std::convertible_to<bool>;
    requires std::constructible_from<T, SystemBus&>;
    { svc.setChangeCallback(typename T::ChangeCallback{}) } -> std::same_as<void>;
    { constSvc.modems() } -> std::same_as<const std::vector<CellularModemInfo>&>;
    { constSvc.primaryModem() } -> std::same_as<const CellularModemInfo*>;
    { svc.setModemEnabled(std::string{}, false) } -> std::same_as<void>;
    { svc.setAllModemsEnabled(false) } -> std::same_as<void>;
  };

} // namespace noctalia::platform

class ModemManagerImpl {
public:
  using ChangeCallback = std::function<void()>;

  static constexpr bool kSupported = true;

  explicit ModemManagerImpl(SystemBus& bus);
  ~ModemManagerImpl();

  ModemManagerImpl(const ModemManagerImpl&) = delete;
  ModemManagerImpl& operator=(const ModemManagerImpl&) = delete;

  void setChangeCallback(ChangeCallback callback);

  const std::vector<CellularModemInfo>& modems() const noexcept { return m_modems; }

  // The modem that best represents the device right now: a connected one if any,
  // otherwise the first enabled one, otherwise the first modem at all.
  const CellularModemInfo* primaryModem() const noexcept;

  // Enable / disable the modem radio (Modem.Enable). State arrives via PropertiesChanged.
  void setModemEnabled(const std::string& modemPath, bool enabled);
  void setAllModemsEnabled(bool enabled);

private:
  struct Impl;
  friend struct Impl;

  // Re-reads the whole modem set from the daemon's ObjectManager.
  void refresh();
  void emitChanged();

  std::unique_ptr<Impl> m_impl;
  std::vector<CellularModemInfo> m_modems;
  ChangeCallback m_changeCallback;
};

static_assert(noctalia::platform::ModemBackend<NOCTALIA_MODEM_IMPL>);

class ModemManagerService final : public noctalia::platform::ServiceShell<NOCTALIA_MODEM_IMPL> {
public:
  using Base = noctalia::platform::ServiceShell<NOCTALIA_MODEM_IMPL>;
  using Base::Base;
};
