#include "platform/freebsd/freebsd_network_factory.h"

#include "core/log.h"
#include "dbus/network/network_manager_service.h"
#include "dbus/network/network_secret_agent.h"
#include "dbus/network/wpa_supplicant_service.h"
#include "dbus/system_bus.h"
#include "platform/freebsd/freebsd_network_service.h"

#include <cctype>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace {

  constexpr Logger kLog("app");

  std::string_view trimLeft(std::string_view sv) noexcept {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r')) {
      sv.remove_prefix(1);
    }
    return sv;
  }

  std::string_view trimRight(std::string_view sv) noexcept {
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r')) {
      sv.remove_suffix(1);
    }
    return sv;
  }

  std::string_view parseRcValue(std::string_view rhs) noexcept {
    rhs = trimLeft(rhs);

    bool inSingle = false;
    bool inDouble = false;
    std::size_t commentPos = rhs.size();
    for (std::size_t i = 0; i < rhs.size(); ++i) {
      const char ch = rhs[i];
      if (ch == '\\' && inDouble && i + 1 < rhs.size()) {
        ++i;
        continue;
      }
      if (ch == '\'' && !inDouble) {
        inSingle = !inSingle;
      } else if (ch == '"' && !inSingle) {
        inDouble = !inDouble;
      } else if (ch == '#' && !inSingle && !inDouble) {
        commentPos = i;
        break;
      }
    }

    rhs = trimRight(rhs.substr(0, commentPos));
    if (rhs.size() >= 2 && ((rhs.front() == '"' && rhs.back() == '"') || (rhs.front() == '\'' && rhs.back() == '\''))) {
      // Only strip outer quotes when the opening quote closes at the end of the token.
      const char quote = rhs.front();
      std::size_t closePos = std::string_view::npos;
      for (std::size_t i = 1; i < rhs.size(); ++i) {
        if (rhs[i] == '\\' && quote == '"' && i + 1 < rhs.size()) {
          ++i;
          continue;
        }
        if (rhs[i] == quote) {
          closePos = i;
          break;
        }
      }
      if (closePos == rhs.size() - 1) {
        rhs = rhs.substr(1, rhs.size() - 2);
      }
    }

    return trimRight(trimLeft(rhs));
  }

  std::optional<bool> parseCheckYesNo(std::string_view value) noexcept {
    std::string lower;
    lower.reserve(value.size());
    for (const char ch : value) {
      lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    if (lower == "yes" || lower == "true" || lower == "on" || lower == "1") {
      return true;
    }
    if (lower == "no" || lower == "false" || lower == "off" || lower == "0") {
      return false;
    }
    return std::nullopt;
  }

} // namespace

namespace freebsd_network_factory {

  std::optional<bool> parseRcConfServiceEnabled(std::string_view content, std::string_view varName) {
    if (varName.empty()) {
      return std::nullopt;
    }

    std::optional<bool> result;
    std::size_t lineStart = 0;
    while (lineStart <= content.size()) {
      const std::size_t lineEnd = content.find('\n', lineStart);
      const std::string_view rawLine = lineEnd == std::string_view::npos
          ? content.substr(lineStart)
          : content.substr(lineStart, lineEnd - lineStart);
      lineStart = (lineEnd == std::string_view::npos) ? (content.size() + 1) : (lineEnd + 1);

      const std::string_view line = trimLeft(rawLine);
      if (line.empty() || line.front() == '#') {
        continue;
      }
      if (!line.starts_with(varName) || line.size() <= varName.size() || line[varName.size()] != '=') {
        continue;
      }

      const std::string_view value = parseRcValue(line.substr(varName.size() + 1));
      if (const auto parsed = parseCheckYesNo(value); parsed.has_value()) {
        result = parsed;
      }
    }
    return result;
  }

  bool isBsdnmdRcEnabled(const std::vector<std::filesystem::path>& rcFiles) {
    std::optional<bool> enabled;
    for (const auto& path : rcFiles) {
      std::error_code ec;
      const auto status = std::filesystem::status(path, ec);
      if (ec || !std::filesystem::is_regular_file(status)) {
        continue;
      }

      std::ifstream file(path, std::ios::in | std::ios::binary);
      if (!file.is_open()) {
        continue;
      }

      std::ostringstream ss;
      ss << file.rdbuf();
      if (file.bad()) {
        continue;
      }

      if (const auto parsed = parseRcConfServiceEnabled(ss.str(), "bsdnmd_enable"); parsed.has_value()) {
        enabled = parsed;
      }
    }
    return enabled.value_or(false);
  }

  BackendChoice selectBackend(bool hasSystemBus, bool nmOwned, bool bsdnmdEnabled, bool wpaOwned) noexcept {
    if (hasSystemBus && (nmOwned || bsdnmdEnabled)) {
      return BackendChoice::NetworkManager;
    }
    if (hasSystemBus && wpaOwned) {
      return BackendChoice::WpaSupplicant;
    }
    return BackendChoice::Native;
  }

} // namespace freebsd_network_factory

NetworkBackendBundle FreebsdNetworkFactoryImpl::create(SystemBus* systemBus) {
  NetworkBackendBundle bundle;

  const bool hasSystemBus = systemBus != nullptr;
  const bool nmOwned = hasSystemBus && systemBus->nameHasOwner("org.freedesktop.NetworkManager");
  const std::vector<std::filesystem::path> defaultRcFiles = {
      "/etc/rc.conf",
      "/etc/rc.conf.local",
      "/etc/rc.conf.d/bsdnmd",
      "/usr/local/etc/rc.conf.d/bsdnmd",
  };
  const bool bsdnmdEnabled = hasSystemBus && !nmOwned && freebsd_network_factory::isBsdnmdRcEnabled(defaultRcFiles);
  const bool wpaOwned = hasSystemBus && systemBus->nameHasOwner("fi.w1.wpa_supplicant1");

  if (freebsd_network_factory::selectBackend(hasSystemBus, nmOwned, bsdnmdEnabled, wpaOwned)
      == freebsd_network_factory::BackendChoice::NetworkManager) {
    try {
      bundle.service = std::make_unique<NetworkManagerService>(*systemBus);
      if (bundle.service->available()) {
        kLog.info("network service active (FreeBSD NetworkManager / bsdnmd)");
      } else {
        kLog.info("network service waiting for FreeBSD NetworkManager (bsdnmd)");
      }
      try {
        bundle.nmSecretAgent = std::make_unique<NetworkSecretAgent>(*systemBus);
      } catch (const std::exception& e) {
        kLog.warn("FreeBSD network secret agent disabled: {}", e.what());
        bundle.nmSecretAgent.reset();
      }
      return bundle;
    } catch (const std::exception& e) {
      kLog.warn("FreeBSD NetworkManager backend unavailable ({}), falling back", e.what());
      bundle.service.reset();
    }
  }

  // Prefer D-Bus wpa_supplicant when ports security/wpa_supplicant is active on the system bus.
  if (wpaOwned) {
    try {
      bundle.service = std::make_unique<WpaSupplicantService>(*systemBus);
      kLog.info("network service active (FreeBSD wpa_supplicant D-Bus)");
      return bundle;
    } catch (const std::exception& e) {
      kLog.warn("FreeBSD wpa_supplicant D-Bus unavailable ({}), falling back to native backend", e.what());
    }
  }

  try {
    bundle.service = std::make_unique<FreebsdNetworkService>();
    kLog.info("network service active (FreeBSD native ifconfig/lib80211/wpa_supplicant)");
  } catch (const std::exception& e) {
    kLog.warn("FreeBSD native network backend disabled: {}", e.what());
  }

  return bundle;
}
