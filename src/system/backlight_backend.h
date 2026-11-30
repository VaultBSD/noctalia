#pragma once

#include "core/platform_backends.h"
#include "core/platform_service.h"

#include <concepts>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class WaylandConnection;

/// Platform-neutral descriptor for an enumerated panel backlight device.
struct BacklightDeviceInfo {
  std::string name;
  std::string driverName;
  std::string canonicalName;
  std::string devicePath;
  std::string watchPath;
  std::string type;
  std::string connectorName;
  bool exactDrmMatch = false;
  int maxRaw = 100;
  float currentBrightness = 0.0F;
  std::vector<std::uint32_t> discreteLevels;

  [[nodiscard]] bool matchesSpec(std::string_view deviceSpec) const noexcept {
    if (deviceSpec.empty()) {
      return false;
    }
    const auto slash = deviceSpec.rfind('/');
    const std::string_view specName = slash != std::string_view::npos ? deviceSpec.substr(slash + 1) : deviceSpec;
    if (specName.empty()) {
      return false;
    }
    return specName == name
        || (!driverName.empty() && specName == driverName)
        || (!canonicalName.empty() && specName == canonicalName);
  }
};

namespace noctalia::platform {

  template <typename T>
  concept BacklightBackend =
      requires(const WaylandConnection& wayland, const BacklightDeviceInfo& dev, std::uint32_t rawValue) {
        { T::kSupported } -> std::convertible_to<bool>;
        { T::enumeratePanelDevices(wayland) } -> std::same_as<std::vector<BacklightDeviceInfo>>;
        { T::listDeviceNames() } -> std::same_as<std::vector<std::string>>;
        { T::readBrightness(dev) } -> std::same_as<std::optional<float>>;
        { T::writeRawBrightness(dev, rawValue) } -> std::same_as<bool>;
      };

} // namespace noctalia::platform

class LinuxSysfsBacklightBackendImpl {
public:
  static constexpr bool kSupported = noctalia::platform::kHasSysfsBacklight;

  static std::vector<BacklightDeviceInfo> enumeratePanelDevices(const WaylandConnection& wayland);
  static std::vector<std::string> listDeviceNames();
  static std::optional<float> readBrightness(const BacklightDeviceInfo& dev);
  static bool writeRawBrightness(const BacklightDeviceInfo& dev, std::uint32_t rawValue);
};

#include "platform/freebsd/freebsd_backlight_backend.h"

static_assert(noctalia::platform::BacklightBackend<NOCTALIA_BACKLIGHT_BACKEND_IMPL>);

class ActiveBacklightBackend final : public noctalia::platform::ServiceShell<NOCTALIA_BACKLIGHT_BACKEND_IMPL> {
public:
  using Base = noctalia::platform::ServiceShell<NOCTALIA_BACKLIGHT_BACKEND_IMPL>;
  using Base::Base;
};
