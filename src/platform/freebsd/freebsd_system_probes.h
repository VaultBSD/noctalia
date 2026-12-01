#pragma once

#include "system/cpu_freq.h"
#include "system/cpu_stat.h"
#include "system/cpu_temp_sensor.h"
#include "system/disk_mounts.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace noctalia::platform::freebsd {

  struct MemorySample {
    std::uint64_t totalKb = 0;
    std::uint64_t usedKb = 0;
    std::uint64_t swapTotalKb = 0;
    std::uint64_t swapUsedKb = 0;
  };

  noctalia::system::cpu_freq::CpuFreqs readCpuFreqs();
  std::optional<noctalia::system::cpu_stat::Totals> readCpuStatTotals();
  std::optional<std::vector<noctalia::system::cpu_stat::Totals>> readCpuStatCoreTotals();
  std::optional<noctalia::system::cpu_temp::Reading> readCpuTemp();
  std::vector<DiskMount> readPhysicalDiskMounts();

  std::optional<std::uint64_t> readOsBirthTimestamp();
  std::optional<std::chrono::seconds> readSystemUptime();

  std::string readCpuModel();
  std::string detectGpu();
  std::string detectMemoryTotal();

  bool isPhysicalInterface(std::string_view iface);
  std::uint64_t readZfsEvictableArcKb();
  std::optional<MemorySample> readMemoryKb();
  std::optional<std::unordered_map<std::string, std::pair<std::uint64_t, std::uint64_t>>> readNetBytes();
  std::optional<std::array<double, 3>> readLoadAvg();

} // namespace noctalia::platform::freebsd
