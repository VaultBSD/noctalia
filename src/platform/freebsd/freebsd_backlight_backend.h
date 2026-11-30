#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

struct BacklightDeviceInfo;
class WaylandConnection;

struct FreebsdBacklightProbeData {
  std::string driverName;
  bool isPanel = false;
  std::uint32_t brightness = 0;
  std::vector<std::uint32_t> discreteLevels;
};

struct FreebsdBacklightDeviceKey {
  std::uint64_t dev = 0;
  std::uint64_t rdev = 0;
  std::string canonicalName;
};

struct FreebsdBacklightOps {
  std::function<std::optional<FreebsdBacklightProbeData>(const std::string& path)> probeDevice;
  std::function<bool(const std::string& path, std::uint32_t value)> writeBrightness;
  std::function<std::optional<FreebsdBacklightDeviceKey>(const std::string& path)> deviceKey;
};

class FreebsdBacklightBackendImpl {
public:
  static constexpr bool kSupported = true;

  static std::vector<BacklightDeviceInfo> enumeratePanelDevices(const WaylandConnection& wayland);
  static std::vector<std::string> listDeviceNames();
  static std::optional<float> readBrightness(const BacklightDeviceInfo& dev);
  static bool writeRawBrightness(const BacklightDeviceInfo& dev, std::uint32_t rawValue);

  [[nodiscard]] static std::uint32_t
  snapToNearestLevel(std::uint32_t rawValue, const std::vector<std::uint32_t>& levels) noexcept;

  static std::vector<BacklightDeviceInfo> enumeratePanelDevicesInDir(
      std::string_view dirPath, const WaylandConnection& wayland, const FreebsdBacklightOps& ops
  );
  static std::vector<std::string> listDeviceNamesInDir(std::string_view dirPath, const FreebsdBacklightOps& ops);
  static FreebsdBacklightOps defaultOps();
};
