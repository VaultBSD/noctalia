#include "core/platform_backends.h"
#include "platform/freebsd/freebsd_backlight_backend.h"
#include "system/backlight_backend.h"
#include "tests/test_check.h"
#include "wayland/wayland_connection.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

  namespace fs = std::filesystem;

  class TempBacklightDir {
  public:
    TempBacklightDir() {
      m_dir = fs::temp_directory_path() / ("noctalia-freebsd-backlight-test-" + std::to_string(::getpid()));
      std::error_code ec;
      fs::remove_all(m_dir, ec);
      fs::create_directories(m_dir);
    }

    ~TempBacklightDir() {
      std::error_code ec;
      fs::remove_all(m_dir, ec);
    }

    TempBacklightDir(const TempBacklightDir&) = delete;
    TempBacklightDir& operator=(const TempBacklightDir&) = delete;

    const fs::path& dir() const noexcept { return m_dir; }

  private:
    fs::path m_dir;
  };

  void touchFile(const fs::path& path) {
    std::ofstream out(path);
    out << "stub";
  }

  static_assert(noctalia::platform::BacklightBackend<LinuxSysfsBacklightBackendImpl>);
  static_assert(noctalia::platform::BacklightBackend<FreebsdBacklightBackendImpl>);

} // namespace

int main() {
  {
    BacklightDeviceInfo dev;
    dev.name = "amdgpu_bl00";
    dev.driverName = "amdgpu_bl0";
    dev.canonicalName = "backlight0";
    dev.devicePath = "/dev/backlight/amdgpu_bl00";

    TEST_CHECK(dev.matchesSpec("amdgpu_bl00"));
    TEST_CHECK(dev.matchesSpec("amdgpu_bl0"));
    TEST_CHECK(dev.matchesSpec("backlight0"));
    TEST_CHECK(dev.matchesSpec("/dev/backlight/amdgpu_bl00"));
    TEST_CHECK(!dev.matchesSpec("intel_backlight"));
    TEST_CHECK(!dev.matchesSpec(""));
  }

  {
    const std::vector<std::uint32_t> emptyLevels;
    TEST_CHECK(FreebsdBacklightBackendImpl::snapToNearestLevel(42, emptyLevels) == 42);
    TEST_CHECK(FreebsdBacklightBackendImpl::snapToNearestLevel(180, emptyLevels) == 100);

    const std::vector<std::uint32_t> discrete{0, 33, 66, 100};
    TEST_CHECK(FreebsdBacklightBackendImpl::snapToNearestLevel(10, discrete) == 0);
    TEST_CHECK(FreebsdBacklightBackendImpl::snapToNearestLevel(20, discrete) == 33);
    TEST_CHECK(FreebsdBacklightBackendImpl::snapToNearestLevel(50, discrete) == 66);
    TEST_CHECK(FreebsdBacklightBackendImpl::snapToNearestLevel(95, discrete) == 100);
  }

  {
    TempBacklightDir tempDir;
    const fs::path bl00 = tempDir.dir() / "amdgpu_bl00";
    const fs::path bl0 = tempDir.dir() / "backlight0";
    const fs::path kbd1 = tempDir.dir() / "asus_kbd1";
    const fs::path bl1 = tempDir.dir() / "backlight1";
    touchFile(bl00);
    touchFile(bl0);
    touchFile(kbd1);
    touchFile(bl1);

    const std::map<std::string, FreebsdBacklightProbeData> probes{
        {bl00.string(), {.driverName = "amdgpu_bl0", .isPanel = true, .brightness = 40, .discreteLevels = {}}},
        {bl0.string(), {.driverName = "amdgpu_bl0", .isPanel = true, .brightness = 40, .discreteLevels = {}}},
        {kbd1.string(),
         {.driverName = "ASUS N-KEY Keyboard", .isPanel = false, .brightness = 33, .discreteLevels = {0, 33, 66, 100}}},
        {bl1.string(),
         {.driverName = "ASUS N-KEY Keyboard", .isPanel = false, .brightness = 33, .discreteLevels = {0, 33, 66, 100}}},
    };

    const std::map<std::string, FreebsdBacklightDeviceKey> keys{
        {bl00.string(), {.dev = 1, .rdev = 184, .canonicalName = "backlight0"}},
        {bl0.string(), {.dev = 1, .rdev = 184, .canonicalName = "backlight0"}},
        {kbd1.string(), {.dev = 1, .rdev = 185, .canonicalName = "backlight1"}},
        {bl1.string(), {.dev = 1, .rdev = 185, .canonicalName = "backlight1"}},
    };

    FreebsdBacklightOps ops{
        .probeDevice = [&](const std::string& path) -> std::optional<FreebsdBacklightProbeData> {
          const auto it = probes.find(path);
          return it != probes.end() ? std::optional(it->second) : std::nullopt;
        },
        .writeBrightness = [](const std::string&, std::uint32_t) { return true; },
        .deviceKey = [&](const std::string& path) -> std::optional<FreebsdBacklightDeviceKey> {
          const auto it = keys.find(path);
          return it != keys.end() ? std::optional(it->second) : std::nullopt;
        },
    };

    const auto listed = FreebsdBacklightBackendImpl::listDeviceNamesInDir(tempDir.dir().string(), ops);
    TEST_CHECK(listed.size() == 1);
    TEST_CHECK(listed[0] == "amdgpu_bl00");

    WaylandConnection emptyWayland;
    const auto emptyEnum =
        FreebsdBacklightBackendImpl::enumeratePanelDevicesInDir(tempDir.dir().string(), emptyWayland, ops);
    TEST_CHECK(emptyEnum.size() == 1);
    TEST_CHECK(emptyEnum[0].name == "amdgpu_bl00");
    TEST_CHECK(emptyEnum[0].canonicalName == "backlight0");
    TEST_CHECK(emptyEnum[0].driverName == "amdgpu_bl0");
    TEST_CHECK(emptyEnum[0].connectorName.empty());
    TEST_CHECK(emptyEnum[0].maxRaw == 100);
    TEST_CHECK(emptyEnum[0].currentBrightness > 0.39F && emptyEnum[0].currentBrightness < 0.41F);
  }

  return 0;
}
