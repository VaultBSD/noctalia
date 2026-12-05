#pragma once

#include "dbus/network/network_backend_bundle.h"

#include <filesystem>
#include <optional>
#include <string_view>
#include <vector>

class SystemBus;

namespace freebsd_network_factory {

  enum class BackendChoice { NetworkManager, WpaSupplicant, Native };

  [[nodiscard]] std::optional<bool> parseRcConfServiceEnabled(std::string_view content, std::string_view varName);
  [[nodiscard]] bool isBsdnmdRcEnabled(const std::vector<std::filesystem::path>& rcFiles);
  [[nodiscard]] BackendChoice
  selectBackend(bool hasSystemBus, bool nmOwned, bool bsdnmdEnabled, bool wpaOwned) noexcept;

} // namespace freebsd_network_factory

class FreebsdNetworkFactoryImpl {
public:
  static constexpr bool kSupported = true;

  static NetworkBackendBundle create(SystemBus* systemBus);
};
