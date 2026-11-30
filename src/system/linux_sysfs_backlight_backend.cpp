#include "core/log.h"
#include "core/platform_backends.h"
#include "system/backlight_backend.h"
#include "util/string_utils.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <dirent.h>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <string_view>

namespace {

  constexpr Logger kLog("brightness.sysfs");
  namespace fs = std::filesystem;

  int readSysfsInt(const std::string& path) {
    std::ifstream file(path);
    int value = -1;
    if (file.is_open()) {
      file >> value;
    }
    return value;
  }

  float normalizedBrightness(int currentRaw, int maxRaw) {
    if (currentRaw < 0 || maxRaw <= 0) {
      return 0.0F;
    }
    return std::clamp(static_cast<float>(currentRaw) / static_cast<float>(maxRaw), 0.0F, 1.0F);
  }

  std::string readBacklightType(const std::string& sysfsPath) {
    std::ifstream file(sysfsPath + "/type");
    std::string type;
    if (!file.is_open()) {
      return {};
    }
    std::getline(file, type);
    return StringUtils::toLower(StringUtils::trim(type));
  }

  const WaylandOutput* findOutputByConnector(const WaylandConnection& wayland, std::string_view connectorName) {
    if (connectorName.empty()) {
      return nullptr;
    }
    for (const auto& output : wayland.outputs()) {
      if (output.connectorName == connectorName) {
        return &output;
      }
    }
    return nullptr;
  }

  struct BacklightConnectorResolution {
    std::string connectorName;
    bool exactDrmMatch = false;
  };

  BacklightConnectorResolution
  resolveBacklightConnector(const std::string& sysfsPath, const WaylandConnection& wayland) {
    std::error_code ec;

    const auto devicePath = fs::canonical(sysfsPath + "/device", ec);
    if (ec) {
      return {};
    }

    const std::string devicePathStr = devicePath.string();
    const std::string drmClassPath = "/sys/class/drm";
    DIR* dir = ::opendir(drmClassPath.c_str());
    if (dir == nullptr) {
      return {};
    }

    std::string match;
    while (auto* entry = ::readdir(dir)) {
      const std::string name = entry->d_name;
      if (!name.contains('-')) {
        continue;
      }

      const auto dashPos = name.find('-');
      if (dashPos == std::string::npos) {
        continue;
      }

      const std::string connector = name.substr(dashPos + 1);
      if (findOutputByConnector(wayland, connector) == nullptr) {
        continue;
      }

      const auto drmConnectorPath = fs::canonical(fs::path(drmClassPath) / name, ec);
      if (ec) {
        continue;
      }

      const std::string drmConnectorStr = drmConnectorPath.string();
      if (devicePathStr == drmConnectorStr || devicePathStr.starts_with(drmConnectorStr + "/")) {
        match = connector;
        break;
      }
    }
    ::closedir(dir);

    if (!match.empty()) {
      return {.connectorName = match, .exactDrmMatch = true};
    }

    for (const auto& output : wayland.outputs()) {
      if (output.connectorName.starts_with("eDP")) {
        return {.connectorName = output.connectorName, .exactDrmMatch = false};
      }
    }

    return {};
  }

} // namespace

std::vector<BacklightDeviceInfo>
LinuxSysfsBacklightBackendImpl::enumeratePanelDevices(const WaylandConnection& wayland) {
  if constexpr (!noctalia::platform::kHasSysfsBacklight) {
    (void)wayland;
    return {};
  }

  const std::string backlightDir = "/sys/class/backlight";
  DIR* dir = ::opendir(backlightDir.c_str());
  if (dir == nullptr) {
    kLog.debug("no /sys/class/backlight directory");
    return {};
  }

  std::vector<BacklightDeviceInfo> devices;
  while (auto* entry = ::readdir(dir)) {
    const std::string name = entry->d_name;
    if (name == "." || name == "..") {
      continue;
    }

    const std::string path = std::format("{}/{}", backlightDir, name);
    const int maxBrightness = readSysfsInt(path + "/max_brightness");
    if (maxBrightness <= 0) {
      continue;
    }

    const BacklightConnectorResolution resolution = resolveBacklightConnector(path, wayland);
    const int requested = readSysfsInt(path + "/brightness");

    BacklightDeviceInfo dev;
    dev.name = name;
    dev.driverName = name;
    dev.canonicalName = name;
    dev.devicePath = path;
    dev.watchPath = path + "/brightness";
    dev.type = readBacklightType(path);
    dev.connectorName = resolution.connectorName;
    dev.exactDrmMatch = resolution.exactDrmMatch;
    dev.maxRaw = maxBrightness;
    dev.currentBrightness = normalizedBrightness(requested, maxBrightness);
    devices.push_back(std::move(dev));
  }
  ::closedir(dir);

  return devices;
}

std::vector<std::string> LinuxSysfsBacklightBackendImpl::listDeviceNames() {
  if constexpr (!noctalia::platform::kHasSysfsBacklight) {
    return {};
  }

  const std::string backlightDir = "/sys/class/backlight";
  DIR* dir = ::opendir(backlightDir.c_str());
  if (dir == nullptr) {
    return {};
  }

  std::vector<std::string> names;
  while (auto* entry = ::readdir(dir)) {
    const std::string name = entry->d_name;
    if (name == "." || name == "..") {
      continue;
    }
    names.push_back(name);
  }
  ::closedir(dir);
  std::ranges::sort(names);
  return names;
}

std::optional<float> LinuxSysfsBacklightBackendImpl::readBrightness(const BacklightDeviceInfo& dev) {
  if constexpr (!noctalia::platform::kHasSysfsBacklight) {
    (void)dev;
    return std::nullopt;
  }
  if (dev.devicePath.empty() || dev.maxRaw <= 0) {
    return std::nullopt;
  }
  const int requested = readSysfsInt(dev.devicePath + "/brightness");
  if (requested < 0) {
    return std::nullopt;
  }
  return normalizedBrightness(requested, dev.maxRaw);
}

bool LinuxSysfsBacklightBackendImpl::writeRawBrightness(const BacklightDeviceInfo& dev, std::uint32_t rawValue) {
  if constexpr (!noctalia::platform::kHasSysfsBacklight) {
    (void)dev;
    (void)rawValue;
    return false;
  }

  const std::string brightnessPath = dev.devicePath + "/brightness";
  std::ofstream file(brightnessPath);
  if (!file.is_open()) {
    kLog.warn("cannot open sysfs brightness file '{}'", brightnessPath);
    return false;
  }
  file << rawValue;
  file.close();
  if (file.fail()) {
    kLog.warn("failed to write brightness to '{}'", brightnessPath);
    return false;
  }
  return true;
}
