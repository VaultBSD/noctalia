#include "platform/freebsd/freebsd_system_probes.h"

#include "i18n/i18n.h"
#include "system/format_units.h"
#include "util/string_utils.h"

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <ctime>
#include <format>
#include <ifaddrs.h>
#include <net/if.h>
#include <net/if_dl.h>
#include <ranges>
#include <sstream>
#include <sys/mount.h>
#include <sys/param.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/ucred.h>
#include <unordered_map>
#include <vm/vm_param.h>

namespace noctalia::platform::freebsd {

  namespace {

    std::string readSysctlString(const char* name) {
      std::size_t len = 0;
      if (::sysctlbyname(name, nullptr, &len, nullptr, 0) != 0 || len == 0) {
        return {};
      }
      std::string out(len, '\0');
      if (::sysctlbyname(name, out.data(), &len, nullptr, 0) != 0) {
        return {};
      }
      while (!out.empty() && out.back() == '\0') {
        out.pop_back();
      }
      return StringUtils::trim(out);
    }

    std::optional<std::uint64_t> readSysctlU64(const char* name) {
      std::uint64_t value = 0;
      std::size_t len = sizeof(value);
      if (::sysctlbyname(name, &value, &len, nullptr, 0) == 0 && len == sizeof(value)) {
        return value;
      }
      std::uint32_t value32 = 0;
      len = sizeof(value32);
      if (::sysctlbyname(name, &value32, &len, nullptr, 0) == 0 && len == sizeof(value32)) {
        return static_cast<std::uint64_t>(value32);
      }
      return std::nullopt;
    }

    std::optional<double> readSysctlDecikelvin(const char* name) {
      int raw = 0;
      std::size_t size = sizeof(raw);
      if (::sysctlbyname(name, &raw, &size, nullptr, 0) != 0 || size != sizeof(raw) || raw <= 0) {
        return std::nullopt;
      }
      const double celsius = (static_cast<double>(raw) - 2731.5) / 10.0;
      if (celsius < -50.0 || celsius > 150.0) {
        return std::nullopt;
      }
      return celsius;
    }

  } // namespace

  noctalia::system::cpu_freq::CpuFreqs readCpuFreqs() {
    noctalia::system::cpu_freq::CpuFreqs freqs;
    int ncpu = 0;
    std::size_t ncpuSize = sizeof(ncpu);
    if (::sysctlbyname("hw.ncpu", &ncpu, &ncpuSize, nullptr, 0) == 0 && ncpu > 0) {
      double totalMhz = 0.0;
      std::size_t count = 0;
      for (int i = 0; i < ncpu; ++i) {
        const std::string name = std::format("dev.cpu.{}.freq", i);
        int mhz = 0;
        std::size_t mhzSize = sizeof(mhz);
        if (::sysctlbyname(name.c_str(), &mhz, &mhzSize, nullptr, 0) == 0 && mhz > 0) {
          totalMhz += static_cast<double>(mhz);
          ++count;
        }
      }
      if (count > 0) {
        freqs.curMhz = totalMhz / static_cast<double>(count);
      }
    }

    std::size_t levelsSize = 0;
    if (::sysctlbyname("dev.cpu.0.freq_levels", nullptr, &levelsSize, nullptr, 0) == 0 && levelsSize > 0) {
      std::string levels(levelsSize, '\0');
      if (::sysctlbyname("dev.cpu.0.freq_levels", levels.data(), &levelsSize, nullptr, 0) == 0) {
        while (!levels.empty() && levels.back() == '\0') {
          levels.pop_back();
        }
        std::istringstream iss{levels};
        std::string token;
        int bestMhz = 0;
        while (iss >> token) {
          const auto slash = token.find('/');
          const std::string_view mhzView =
              slash == std::string::npos ? std::string_view(token) : std::string_view(token).substr(0, slash);
          int mhz = 0;
          const auto [ptr, ec] = std::from_chars(mhzView.data(), mhzView.data() + mhzView.size(), mhz);
          if (ec == std::errc{} && ptr == mhzView.data() + mhzView.size()) {
            bestMhz = std::max(bestMhz, mhz);
          }
        }
        if (bestMhz > 0) {
          freqs.maxMhz = static_cast<double>(bestMhz);
        }
      }
    }
    return freqs;
  }

  std::optional<noctalia::system::cpu_stat::Totals> readCpuStatTotals() {
    std::array<long, CPUSTATES> cpTime{};
    std::size_t size = sizeof(cpTime);
    if (::sysctlbyname("kern.cp_time", cpTime.data(), &size, nullptr, 0) != 0 || size < sizeof(cpTime)) {
      return std::nullopt;
    }
    noctalia::system::cpu_stat::Totals totals{};
    totals.idle = static_cast<std::uint64_t>(std::max(0L, cpTime[CP_IDLE]));
    for (std::size_t i = 0; i < CPUSTATES; ++i) {
      totals.total += static_cast<std::uint64_t>(std::max(0L, cpTime[i]));
    }
    return totals;
  }

  std::optional<std::vector<noctalia::system::cpu_stat::Totals>> readCpuStatCoreTotals() {
    std::size_t size = 0;
    if (::sysctlbyname("kern.cp_times", nullptr, &size, nullptr, 0) != 0 || size < sizeof(long) * CPUSTATES) {
      return std::nullopt;
    }
    std::vector<long> cpTimes(size / sizeof(long));
    size = cpTimes.size() * sizeof(long);
    if (::sysctlbyname("kern.cp_times", cpTimes.data(), &size, nullptr, 0) != 0) {
      return std::nullopt;
    }
    const std::size_t coreCount = size / (sizeof(long) * CPUSTATES);
    if (coreCount == 0) {
      return std::nullopt;
    }
    std::vector<noctalia::system::cpu_stat::Totals> cores;
    cores.reserve(coreCount);
    for (std::size_t c = 0; c < coreCount; ++c) {
      const long* row = cpTimes.data() + c * CPUSTATES;
      noctalia::system::cpu_stat::Totals totals{};
      totals.idle = static_cast<std::uint64_t>(std::max(0L, row[CP_IDLE]));
      for (std::size_t i = 0; i < CPUSTATES; ++i) {
        totals.total += static_cast<std::uint64_t>(std::max(0L, row[i]));
      }
      cores.push_back(totals);
    }
    return cores;
  }

  std::optional<noctalia::system::cpu_temp::Reading> readCpuTemp() {
    int ncpu = 1;
    std::size_t ncpuSize = sizeof(ncpu);
    if (::sysctlbyname("hw.ncpu", &ncpu, &ncpuSize, nullptr, 0) != 0 || ncpu <= 0) {
      ncpu = 1;
    }
    for (int i = 0; i < ncpu; ++i) {
      const std::string key = std::format("dev.cpu.{}.temperature", i);
      if (const auto tempC = readSysctlDecikelvin(key.c_str())) {
        return noctalia::system::cpu_temp::Reading{.tempC = *tempC, .source = std::format("sysctl:{}", key)};
      }
    }
    if (const auto tempC = readSysctlDecikelvin("hw.acpi.thermal.tz0.temperature")) {
      return noctalia::system::cpu_temp::Reading{
          .tempC = *tempC,
          .source = "sysctl:hw.acpi.thermal.tz0.temperature",
      };
    }
    return std::nullopt;
  }

  std::vector<DiskMount> readPhysicalDiskMounts() {
    const int count = ::getfsstat(nullptr, 0, MNT_NOWAIT);
    if (count <= 0) {
      return {};
    }

    std::vector<struct statfs> mntbuf(static_cast<std::size_t>(count) + 4U);
    const int populated =
        ::getfsstat(mntbuf.data(), static_cast<long>(mntbuf.size() * sizeof(struct statfs)), MNT_NOWAIT);
    if (populated <= 0) {
      return {};
    }

    std::unordered_map<std::string, DiskMount> bySource;
    for (std::size_t i = 0; i < static_cast<std::size_t>(populated); ++i) {
      std::string source = mntbuf[i].f_mntfromname;
      std::string path = mntbuf[i].f_mntonname;
      std::string filesystem = mntbuf[i].f_fstypename;
      if ((!source.starts_with("/dev/") && filesystem != "zfs") || filesystem == "devfs") {
        continue;
      }
      if (path == "/boot" || path.starts_with("/boot/")) {
        continue;
      }

      const auto it = bySource.find(source);
      if (it == bySource.end() || path.size() < it->second.path.size()) {
        bySource[source] = DiskMount{.path = std::move(path), .source = source, .filesystem = std::move(filesystem)};
      }
    }

    std::vector<DiskMount> mounts;
    mounts.reserve(bySource.size());
    for (auto& entry : bySource) {
      mounts.push_back(std::move(entry.second));
    }
    std::ranges::sort(mounts, {}, &DiskMount::path);
    return mounts;
  }

  std::optional<std::uint64_t> readOsBirthTimestamp() {
    std::uint64_t oldest = 0;
    for (const char* path : {"/", "/etc", "/var", "/home"}) {
      struct stat st{};
      if (::lstat(path, &st) == 0 && st.st_birthtime > 0) {
        const auto birth = static_cast<std::uint64_t>(st.st_birthtime);
        if (oldest == 0 || birth < oldest) {
          oldest = birth;
        }
      }
    }
    if (oldest == 0) {
      struct stat st{};
      if (::stat("/etc/machine-id", &st) == 0 && st.st_mtime > 0) {
        oldest = static_cast<std::uint64_t>(st.st_mtime);
      } else if (::stat("/etc/hostid", &st) == 0 && st.st_mtime > 0) {
        oldest = static_cast<std::uint64_t>(st.st_mtime);
      }
    }
    if (oldest == 0) {
      return std::nullopt;
    }
    return oldest;
  }

  std::optional<std::chrono::seconds> readSystemUptime() {
    struct timespec ts{};
    if (::clock_gettime(CLOCK_UPTIME, &ts) == 0 && ts.tv_sec >= 0) {
      return std::chrono::seconds{static_cast<std::int64_t>(ts.tv_sec)};
    }
    return std::nullopt;
  }

  std::string readCpuModel() {
    const std::string model = readSysctlString("hw.model");
    if (!model.empty()) {
      return model;
    }
    return i18n::tr("system.hardware.unknown-cpu");
  }

  std::string detectGpu() {
    std::vector<std::string> gpus;
    for (int i = 0; i < 8; ++i) {
      std::string desc = readSysctlString(std::format("dev.vgapci.{}.%desc", i).c_str());
      if (desc.empty()) {
        desc = readSysctlString(std::format("dev.virtio_gpu_drm.{}.%desc", i).c_str());
      }
      if (!desc.empty() && !std::ranges::contains(gpus, desc)) {
        gpus.push_back(std::move(desc));
      }
    }
    if (!gpus.empty()) {
      return StringUtils::join(gpus, " · ");
    }
    return i18n::tr("system.hardware.unknown-gpu");
  }

  std::optional<std::uint64_t> readPhysMemBytes() {
    if (const auto physmem = readSysctlU64("hw.physmem"); physmem.has_value() && *physmem > 0) {
      return physmem;
    }
    return std::nullopt;
  }

  std::string detectMemoryTotal() {
    if (const auto physmem = readPhysMemBytes(); physmem.has_value()) {
      return FormatUnits::formatBinaryBytesAsGib(*physmem);
    }
    return i18n::tr("system.hardware.unknown");
  }

  bool isPhysicalInterface(std::string_view iface) {
    for (std::string_view prefix :
         {"lo", "bridge", "tun", "tap", "wg", "gif", "gre", "pflog", "pfsync", "enc", "vlan", "epair"}) {
      if (iface.starts_with(prefix)) {
        return false;
      }
    }
    return !iface.empty();
  }

  std::uint64_t readZfsEvictableArcKb() {
    std::uint64_t arcSize = 0;
    std::uint64_t arcMin = 0;
    std::size_t sizeLen = sizeof(arcSize);
    std::size_t minLen = sizeof(arcMin);
    if (::sysctlbyname("kstat.zfs.misc.arcstats.size", &arcSize, &sizeLen, nullptr, 0) != 0
        || ::sysctlbyname("kstat.zfs.misc.arcstats.c_min", &arcMin, &minLen, nullptr, 0) != 0) {
      return 0;
    }
    return arcSize > arcMin ? (arcSize - arcMin) / 1024ULL : 0;
  }

  std::optional<MemorySample> readMemoryKb() {
    const auto physmem = readSysctlU64("hw.physmem");
    const auto pageSize = readSysctlU64("hw.pagesize");
    const auto freePages = readSysctlU64("vm.stats.vm.v_free_count");
    const auto inactivePages = readSysctlU64("vm.stats.vm.v_inactive_count");
    const auto laundryPages = readSysctlU64("vm.stats.vm.v_laundry_count").value_or(0);
    if (!physmem.has_value()
        || !pageSize.has_value()
        || !freePages.has_value()
        || !inactivePages.has_value()
        || *physmem == 0
        || *pageSize == 0) {
      return std::nullopt;
    }

    const std::uint64_t totalKb = *physmem / 1024ULL;
    std::uint64_t availableKb = ((*freePages + *inactivePages + laundryPages) * *pageSize) / 1024ULL;
    availableKb = std::min(availableKb + readZfsEvictableArcKb(), totalKb);

    std::uint64_t swapTotalKb = 0;
    std::uint64_t swapUsedKb = 0;
    int mib[16];
    std::size_t mibLen = sizeof(mib) / sizeof(mib[0]);
    if (::sysctlnametomib("vm.swap_info", mib, &mibLen) == 0 && mibLen + 1 <= sizeof(mib) / sizeof(mib[0])) {
      for (int idx = 0;; ++idx) {
        mib[mibLen] = idx;
        xswdev xsw{};
        std::size_t xswSize = sizeof(xsw);
        if (::sysctl(mib, static_cast<u_int>(mibLen + 1), &xsw, &xswSize, nullptr, 0) != 0) {
          break;
        }
        if (xsw.xsw_nblks > 0) {
          swapTotalKb += (static_cast<std::uint64_t>(xsw.xsw_nblks) * *pageSize) / 1024ULL;
          swapUsedKb += (static_cast<std::uint64_t>(std::max(0, xsw.xsw_used)) * *pageSize) / 1024ULL;
        }
      }
    } else if (const auto swapTotal = readSysctlU64("vm.swap_total"); swapTotal.has_value()) {
      swapTotalKb = *swapTotal / 1024ULL;
    }

    MemorySample data;
    data.totalKb = totalKb;
    data.usedKb = totalKb - availableKb;
    data.swapTotalKb = swapTotalKb;
    data.swapUsedKb = std::min(swapUsedKb, swapTotalKb);
    return data;
  }

  std::optional<std::vector<NetIfaceSample>> readNetBytes() {
    ifaddrs* ifap = nullptr;
    if (::getifaddrs(&ifap) != 0 || ifap == nullptr) {
      return std::nullopt;
    }

    std::vector<NetIfaceSample> result;
    for (ifaddrs* ifa = ifap; ifa != nullptr; ifa = ifa->ifa_next) {
      if (ifa->ifa_name == nullptr
          || ifa->ifa_addr == nullptr
          || ifa->ifa_addr->sa_family != AF_LINK
          || (ifa->ifa_flags & IFF_LOOPBACK) != 0
          || ifa->ifa_data == nullptr) {
        continue;
      }
      const auto* data = static_cast<const if_data*>(ifa->ifa_data);
      const std::uint64_t rxBytes = data->ifi_ibytes;
      const std::uint64_t txBytes = data->ifi_obytes;
      if (rxBytes == 0 && txBytes == 0) {
        continue;
      }
      result.push_back(NetIfaceSample{.name = ifa->ifa_name, .rxBytes = rxBytes, .txBytes = txBytes});
    }
    ::freeifaddrs(ifap);
    return result;
  }

  std::optional<std::array<double, 3>> readLoadAvg() {
    std::array<double, 3> la{};
    if (::getloadavg(la.data(), 3) != 3) {
      return std::nullopt;
    }
    return la;
  }

} // namespace noctalia::platform::freebsd
