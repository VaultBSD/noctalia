#include "platform/freebsd/freebsd_backlight_backend.h"

#include "core/log.h"
#include "system/backlight_backend.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <filesystem>
#include <limits>
#include <map>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __FreeBSD__
#include <sys/backlight.h>
#include <sys/ioctl.h>
#endif

namespace {

  constexpr Logger kLog("brightness.freebsd");
  constexpr std::string_view kFreebsdBacklightDir = "/dev/backlight";
  constexpr int kFreebsdBacklightMaxRaw = 100;

  namespace fs = std::filesystem;

  [[nodiscard]] bool isGenericBacklightNode(std::string_view name) noexcept {
    constexpr std::string_view kPrefix = "backlight";
    if (!name.starts_with(kPrefix) || name.size() == kPrefix.size()) {
      return false;
    }
    const std::string_view suffix = name.substr(kPrefix.size());
    return std::ranges::all_of(suffix, [](unsigned char ch) { return std::isdigit(ch) != 0; });
  }

  [[nodiscard]] bool isPreferredAlias(std::string_view current, std::string_view candidate) noexcept {
    const bool currentGeneric = isGenericBacklightNode(current);
    const bool candidateGeneric = isGenericBacklightNode(candidate);
    if (currentGeneric != candidateGeneric) {
      return !candidateGeneric;
    }
    return candidate < current;
  }

  [[nodiscard]] std::string resolveAutomaticPanelConnector(const WaylandConnection& wayland) {
    for (std::string_view prefix : {"eDP", "LVDS", "DSI"}) {
      for (const auto& output : wayland.outputs()) {
        if (output.connectorName.starts_with(prefix)) {
          return output.connectorName;
        }
      }
    }
    return {};
  }

  struct DedupedCandidate {
    BacklightDeviceInfo info;
  };

  std::optional<FreebsdBacklightDeviceKey> posixDeviceKey(const std::string& path) {
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0) {
      return std::nullopt;
    }

    FreebsdBacklightDeviceKey key{
        .dev = static_cast<std::uint64_t>(st.st_dev),
        .rdev = static_cast<std::uint64_t>(st.st_rdev),
        .canonicalName = fs::path(path).filename().string(),
    };
    std::error_code ec;
    const fs::path resolved = fs::canonical(path, ec);
    if (!ec && !resolved.filename().empty()) {
      key.canonicalName = resolved.filename().string();
    }
    return key;
  }

#ifdef __FreeBSD__
  int openBacklightFd(const std::string& path, bool readWrite) noexcept {
    const int flags = (readWrite ? O_RDWR : O_RDONLY) | O_CLOEXEC;
    int fd = ::open(path.c_str(), flags);
    if (fd < 0 && !readWrite) {
      fd = ::open(path.c_str(), O_RDWR | O_CLOEXEC);
    }
    return fd;
  }

  std::optional<FreebsdBacklightProbeData> ioctlProbeDevice(const std::string& path) {
    const int fd = openBacklightFd(path, false);
    if (fd < 0) {
      kLog.debug("cannot open FreeBSD backlight '{}': {}", path, std::strerror(errno));
      return std::nullopt;
    }

    struct backlight_info info{};
    const int infoRc = ::ioctl(fd, BACKLIGHTGETINFO, &info);
    const int infoErr = errno;

    struct backlight_props props{};
    const int statusRc = ::ioctl(fd, BACKLIGHTGETSTATUS, &props);
    const int statusErr = errno;
    ::close(fd);

    if (infoRc != 0 || statusRc != 0) {
      kLog.debug(
          "backlight ioctl probe failed for '{}': infoRc={} ({}) statusRc={} ({})", path, infoRc,
          infoRc == 0 ? "ok" : std::strerror(infoErr), statusRc, statusRc == 0 ? "ok" : std::strerror(statusErr)
      );
      return std::nullopt;
    }

    const std::size_t nameLen = ::strnlen(info.name, sizeof(info.name));
    FreebsdBacklightProbeData out{
        .driverName = std::string(info.name, nameLen),
        .isPanel = info.type == BACKLIGHT_TYPE_PANEL,
        .brightness = std::min<std::uint32_t>(props.brightness, static_cast<std::uint32_t>(kFreebsdBacklightMaxRaw)),
    };
    const std::uint32_t levelCount = std::min<std::uint32_t>(props.nlevels, BACKLIGHTMAXLEVELS);
    out.discreteLevels.reserve(levelCount);
    for (std::uint32_t i = 0; i < levelCount; ++i) {
      out.discreteLevels.push_back(props.levels[i]);
    }
    return out;
  }

  bool ioctlWriteBrightness(const std::string& path, std::uint32_t value) {
    const int fd = openBacklightFd(path, true);
    if (fd < 0) {
      kLog.warn("cannot open FreeBSD backlight '{}' for writing: {}", path, std::strerror(errno));
      return false;
    }

    struct backlight_props props{};
    props.brightness = value;
    const int rc = ::ioctl(fd, BACKLIGHTUPDATESTATUS, &props);
    const int savedErr = errno;
    ::close(fd);

    if (rc != 0) {
      kLog.warn("BACKLIGHTUPDATESTATUS({}) failed for '{}': {}", value, path, std::strerror(savedErr));
      return false;
    }
    return true;
  }
#endif

} // namespace

std::uint32_t FreebsdBacklightBackendImpl::snapToNearestLevel(
    std::uint32_t rawValue, const std::vector<std::uint32_t>& levels
) noexcept {
  const std::uint32_t clamped = std::min<std::uint32_t>(rawValue, static_cast<std::uint32_t>(kFreebsdBacklightMaxRaw));
  if (levels.empty()) {
    return clamped;
  }

  std::uint32_t best = levels.front();
  std::uint32_t bestDiff = std::numeric_limits<std::uint32_t>::max();
  for (const std::uint32_t candidate : levels) {
    const std::uint32_t diff = candidate >= clamped ? candidate - clamped : clamped - candidate;
    if (diff < bestDiff) {
      bestDiff = diff;
      best = candidate;
    }
  }
  return best;
}

FreebsdBacklightOps FreebsdBacklightBackendImpl::defaultOps() {
#ifdef __FreeBSD__
  return FreebsdBacklightOps{
      .probeDevice = ioctlProbeDevice,
      .writeBrightness = ioctlWriteBrightness,
      .deviceKey = posixDeviceKey,
  };
#else
  return FreebsdBacklightOps{
      .probeDevice = [](const std::string&) -> std::optional<FreebsdBacklightProbeData> { return std::nullopt; },
      .writeBrightness = [](const std::string&, std::uint32_t) { return false; },
      .deviceKey = posixDeviceKey,
  };
#endif
}

std::vector<BacklightDeviceInfo> FreebsdBacklightBackendImpl::enumeratePanelDevicesInDir(
    std::string_view dirPath, const WaylandConnection& wayland, const FreebsdBacklightOps& ops
) {
  const std::string dirStr(dirPath);
  DIR* dir = ::opendir(dirStr.c_str());
  if (dir == nullptr) {
    kLog.debug("no FreeBSD backlight directory '{}'", dirStr);
    return {};
  }

  std::map<std::pair<std::uint64_t, std::uint64_t>, DedupedCandidate> byDeviceKey;
  std::vector<BacklightDeviceInfo> unkeyed;
  const std::string autoConnector = resolveAutomaticPanelConnector(wayland);

  while (auto* entry = ::readdir(dir)) {
    const std::string name = entry->d_name;
    if (name == "." || name == "..") {
      continue;
    }

    const std::string fullPath = std::format("{}/{}", dirStr, name);
    const std::optional<FreebsdBacklightProbeData> probed = ops.probeDevice ? ops.probeDevice(fullPath) : std::nullopt;
    if (!probed.has_value() || !probed->isPanel) {
      continue;
    }

    const std::optional<FreebsdBacklightDeviceKey> devKey = ops.deviceKey ? ops.deviceKey(fullPath) : std::nullopt;

    BacklightDeviceInfo info;
    info.name = name;
    info.driverName = probed->driverName;
    info.canonicalName = devKey.has_value() ? devKey->canonicalName : name;
    info.devicePath = fullPath;
    info.watchPath.clear();
    info.type = "raw";
    info.connectorName = autoConnector;
    info.exactDrmMatch = false;
    info.maxRaw = kFreebsdBacklightMaxRaw;
    info.currentBrightness =
        std::clamp(static_cast<float>(probed->brightness) / static_cast<float>(kFreebsdBacklightMaxRaw), 0.0F, 1.0F);
    info.discreteLevels = probed->discreteLevels;

    if (!devKey.has_value()) {
      unkeyed.push_back(std::move(info));
      continue;
    }

    const std::pair<std::uint64_t, std::uint64_t> key{devKey->dev, devKey->rdev};
    auto it = byDeviceKey.find(key);
    if (it == byDeviceKey.end()) {
      byDeviceKey.emplace(key, DedupedCandidate{.info = std::move(info)});
    } else if (isPreferredAlias(it->second.info.name, info.name)) {
      it->second.info = std::move(info);
    }
  }
  ::closedir(dir);

  std::vector<BacklightDeviceInfo> results;
  results.reserve(byDeviceKey.size() + unkeyed.size());
  for (auto& [key, cand] : byDeviceKey) {
    (void)key;
    results.push_back(std::move(cand.info));
  }
  for (auto& info : unkeyed) {
    results.push_back(std::move(info));
  }
  std::ranges::sort(results, [](const BacklightDeviceInfo& lhs, const BacklightDeviceInfo& rhs) {
    return lhs.name < rhs.name;
  });
  return results;
}

std::vector<std::string>
FreebsdBacklightBackendImpl::listDeviceNamesInDir(std::string_view dirPath, const FreebsdBacklightOps& ops) {
  const WaylandConnection emptyWayland;
  const auto devices = enumeratePanelDevicesInDir(dirPath, emptyWayland, ops);
  std::vector<std::string> names;
  names.reserve(devices.size());
  for (const auto& dev : devices) {
    names.push_back(dev.name);
  }
  return names;
}

std::vector<BacklightDeviceInfo> FreebsdBacklightBackendImpl::enumeratePanelDevices(const WaylandConnection& wayland) {
  return enumeratePanelDevicesInDir(kFreebsdBacklightDir, wayland, defaultOps());
}

std::vector<std::string> FreebsdBacklightBackendImpl::listDeviceNames() {
  return listDeviceNamesInDir(kFreebsdBacklightDir, defaultOps());
}

std::optional<float> FreebsdBacklightBackendImpl::readBrightness(const BacklightDeviceInfo& dev) {
  const auto ops = defaultOps();
  if (!ops.probeDevice || dev.devicePath.empty()) {
    return std::nullopt;
  }
  const auto probed = ops.probeDevice(dev.devicePath);
  if (!probed.has_value()) {
    return std::nullopt;
  }
  return std::clamp(static_cast<float>(probed->brightness) / static_cast<float>(kFreebsdBacklightMaxRaw), 0.0F, 1.0F);
}

bool FreebsdBacklightBackendImpl::writeRawBrightness(const BacklightDeviceInfo& dev, std::uint32_t rawValue) {
  const auto ops = defaultOps();
  if (!ops.writeBrightness || dev.devicePath.empty()) {
    return false;
  }
  const std::uint32_t target = snapToNearestLevel(rawValue, dev.discreteLevels);
  return ops.writeBrightness(dev.devicePath, target);
}
