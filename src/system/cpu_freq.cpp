#include "system/cpu_freq.h"

#include "util/string_utils.h"
#include "util/sys_utils.h"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <optional>
#include <sstream>
#include <string_view>
#ifdef __FreeBSD__
#include <sys/sysctl.h>
#endif
#include <system_error>
#include <unistd.h>
#include <utility>

namespace noctalia::system::cpu_freq {

  namespace {

    enum class ReadStatus { Ok, Missing, Failed };

    // Parses a kHz integer from an open sysfs attribute; sysfs regenerates it on every read from offset 0.
    ReadStatus readUintFd(int fd, std::uint64_t& value) {
      if (fd < 0) {
        return ReadStatus::Missing;
      }
      char buf[32];
      const ssize_t n = ::pread(fd, buf, sizeof(buf), 0);
      if (n <= 0) {
        return ReadStatus::Failed;
      }
      const std::string_view text = StringUtils::trimRightView(std::string_view(buf, static_cast<std::size_t>(n)));
      if (text.empty()) {
        return ReadStatus::Failed;
      }
      const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
      if (ec != std::errc{} || ptr != text.data() + text.size()) {
        return ReadStatus::Failed;
      }
      return ReadStatus::Ok;
    }

    int openReadOnly(const std::filesystem::path& path) { return ::open(path.c_str(), O_RDONLY | O_CLOEXEC); }

#ifdef __FreeBSD__
    CpuFreqs readFreeBsdFreqs() {
      CpuFreqs freqs;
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

  } // namespace

  Reader::Reader(std::filesystem::path root) : m_root(std::move(root)) {}

  Reader::~Reader() { closeAll(); }

  void Reader::closeAll() noexcept {
    for (const Core& core : m_cores) {
      if (core.curFd >= 0) {
        ::close(core.curFd);
      }
      if (core.maxFd >= 0) {
        ::close(core.maxFd);
      }
    }
    m_cores.clear();
  }

  void Reader::scan() {
    closeAll();
    m_scanned = true;
    m_readsSinceScan = 0;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator{m_root, ec}) {
      if (!entry.is_directory(ec) || !SysUtils::isCpuN(entry.path().filename().string())) {
        continue;
      }
      const auto base = entry.path() / "cpufreq";
      Core core{
          .curFd = openReadOnly(base / "scaling_cur_freq"),
          .maxFd = openReadOnly(base / "scaling_max_freq"),
      };
      if (core.curFd >= 0 || core.maxFd >= 0) {
        m_cores.push_back(core);
      }
    }
  }

  CpuFreqs Reader::read() {
#ifdef __FreeBSD__
    if (m_root == "/sys/devices/system/cpu") {
      return readFreeBsdFreqs();
    }
#endif
    if (!m_scanned || m_readsSinceScan >= kRescanInterval) {
      scan();
    }
    ++m_readsSinceScan;

    CpuFreqs freqs;
    double totalMhz = 0.0;
    std::size_t count = 0;
    std::uint64_t best = 0;
    bool failed = false;
    for (const Core& core : m_cores) {
      std::uint64_t kHz = 0;
      switch (readUintFd(core.curFd, kHz)) {
      case ReadStatus::Ok:
        if (kHz != 0) {
          totalMhz += static_cast<double>(kHz) / 1000.0;
          ++count;
        }
        break;
      case ReadStatus::Failed:
        failed = true;
        break;
      case ReadStatus::Missing:
        break;
      }
      std::uint64_t maxKhz = 0;
      switch (readUintFd(core.maxFd, maxKhz)) {
      case ReadStatus::Ok:
        best = std::max(best, maxKhz);
        break;
      case ReadStatus::Failed:
        failed = true;
        break;
      case ReadStatus::Missing:
        break;
      }
    }
    if (failed) {
      // A core went offline or its cpufreq policy changed; rescan before the next read.
      m_scanned = false;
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
