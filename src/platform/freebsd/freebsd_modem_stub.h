#pragma once

#include "dbus/modem/modem_types.h"

#include <functional>
#include <string>
#include <vector>

class SystemBus;

class FreebsdModemStubImpl {
public:
  using ChangeCallback = std::function<void()>;

  static constexpr bool kSupported = false;

  explicit FreebsdModemStubImpl(SystemBus& /*bus*/) {}

  void setChangeCallback(const ChangeCallback& /*callback*/) {}

  const std::vector<CellularModemInfo>& modems() const noexcept { return m_modems; }
  const CellularModemInfo* primaryModem() const noexcept { return nullptr; }

  void setModemEnabled(const std::string& /*modemPath*/, bool /*enabled*/) {}
  void setAllModemsEnabled(bool /*enabled*/) {}

private:
  std::vector<CellularModemInfo> m_modems;
};
