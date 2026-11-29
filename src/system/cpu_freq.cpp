#include "system/cpu_freq.h"

#include "util/file_utils.h"
#include "util/sys_utils.h"

#include <algorithm>
#include <charconv>
#include <filesystem>
#include <format>
#include <optional>
#include <sstream>
#ifdef __FreeBSD__
#include <sys/sysctl.h>
#endif
#include <system_error>

namespace noctalia::system::cpu_freq {

  namespace {
    // Parse a kHz/mHz integer file, or nullopt on absence/garbage.
    std::optional<std::uint64_t> readUintFile(const std::filesystem::path& path) {
      const auto text = FileUtils::readSmallTextFile(path);
      if (!text.has_value()) {
        return std::nullopt;
      }
      std::uint64_t value = 0;
      const auto [ptr, ec] = std::from_chars(text->data(), text->data() + text->size(), value);
      if (ec != std::errc{} || ptr != text->data() + text->size()) {
        return std::nullopt;
      }
      return value;
    }

  } // namespace

  CpuFreqs readFreqs(const std::filesystem::path& root) {
    CpuFreqs freqs;
#ifdef __FreeBSD__
    if (root == "/sys/devices/system/cpu") {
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
#endif
    double totalMhz = 0.0;
    std::size_t count = 0;
    std::uint64_t best = 0;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator{root, ec}) {
      if (!entry.is_directory(ec) || !SysUtils::isCpuN(entry.path().filename().string())) {
        continue;
      }
      const auto base = entry.path() / "cpufreq";
      if (const auto kHz = readUintFile(base / "scaling_cur_freq"); kHz.has_value() && *kHz != 0) {
        totalMhz += static_cast<double>(*kHz) / 1000.0;
        ++count;
      }
      if (const auto maxKhz = readUintFile(base / "scaling_max_freq"); maxKhz.has_value()) {
        best = std::max(best, *maxKhz);
      }
    }
    if (count > 0) {
      freqs.curMhz = totalMhz / static_cast<double>(count);
    }
    if (best > 0) {
      freqs.maxMhz = static_cast<double>(best) / 1000.0;
    }
    return freqs;
  }

} // namespace noctalia::system::cpu_freq