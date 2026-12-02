#include "core/log.h"
#include "core/process/process_fds.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstring>
#include <format>
#include <string>
#include <string_view>
#include <sys/resource.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <sys/user.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

namespace {

  constexpr Logger kLog("fdlimit");

  std::string rlimitValue(rlim_t value) {
    if (value == RLIM_INFINITY) {
      return "infinity";
    }
    return std::to_string(static_cast<unsigned long long>(value));
  }

  std::string rlimitSummary() {
    rlimit limit{};
    if (getrlimit(RLIMIT_NOFILE, &limit) != 0) {
      return "rlimit_nofile=unavailable";
    }
    return std::format("rlimit_nofile={}/{}", rlimitValue(limit.rlim_cur), rlimitValue(limit.rlim_max));
  }

  bool startsWith(std::string_view value, std::string_view prefix) { return value.starts_with(prefix); }

  std::string bucketTarget(std::string_view target) {
    if (startsWith(target, "socket:")) {
      return "socket";
    }
    if (startsWith(target, "pipe:")) {
      return "pipe";
    }
    if (startsWith(target, "memfd:") || startsWith(target, "/memfd:")) {
      return "memfd";
    }
    if (startsWith(target, "anon_inode:")) {
      return std::string(target);
    }
    constexpr std::string_view kDeletedSuffix = " (deleted)";
    if (target.ends_with(kDeletedSuffix)) {
      const std::size_t slash = target.rfind('/');
      if (slash != std::string::npos) {
        return std::format("{}/*{}", target.substr(0, slash), kDeletedSuffix);
      }
    }
    if (target.size() > 120) {
      return std::format("{}...", target.substr(0, 117));
    }
    return std::string(target);
  }

} // namespace

void ProcessFds::raiseOpenFileLimit() {
  rlimit limit{};
  if (getrlimit(RLIMIT_NOFILE, &limit) != 0) {
    kLog.error("RLIMIT_NOFILE getrlimit failed: {}", std::strerror(errno));
    return;
  }

  const rlim_t previous = limit.rlim_cur;
  if (limit.rlim_cur >= limit.rlim_max) {
    kLog.info("RLIMIT_NOFILE already at hard limit ({})", rlimitValue(previous));
    return;
  }

  limit.rlim_cur = limit.rlim_max;
  if (setrlimit(RLIMIT_NOFILE, &limit) != 0) {
    kLog.error(
        "RLIMIT_NOFILE setrlimit to {} failed: {} (soft limit stays {})", rlimitValue(limit.rlim_max),
        std::strerror(errno), rlimitValue(previous)
    );
    return;
  }

  kLog.info("RLIMIT_NOFILE soft limit raised {} -> {}", rlimitValue(previous), rlimitValue(limit.rlim_max));
}

std::string ProcessFds::describeOpenFileDescriptors(std::size_t maxTargets) {
  const std::string limit = rlimitSummary();
  std::size_t count = 0;
  std::unordered_map<std::string, std::size_t> targetCounts;

  std::array<int, 4> mib{CTL_KERN, KERN_PROC, KERN_PROC_FILEDESC, static_cast<int>(::getpid())};
  std::size_t len = 0;
  if (::sysctl(mib.data(), mib.size(), nullptr, &len, nullptr, 0) != 0 || len == 0) {
    return std::format("open_fds=unavailable (sysctl KERN_PROC_FILEDESC failed: {}), {}", std::strerror(errno), limit);
  }
  // Grow slightly in case a few descriptors open between sizing and fetching.
  len += len / 4 + sizeof(kinfo_file) * 4;
  std::vector<char> buffer(len);
  if (::sysctl(mib.data(), mib.size(), buffer.data(), &len, nullptr, 0) != 0) {
    return std::format("open_fds=unavailable (sysctl KERN_PROC_FILEDESC failed: {}), {}", std::strerror(errno), limit);
  }

  constexpr std::size_t kPathOffset = offsetof(struct kinfo_file, kf_path);
  for (std::size_t offset = 0; offset + sizeof(int) <= len;) {
    const auto* kif = reinterpret_cast<const kinfo_file*>(buffer.data() + offset);
    if (kif->kf_structsize <= 0) {
      break;
    }
    const auto structSize = static_cast<std::size_t>(kif->kf_structsize);
    if (structSize < kPathOffset || offset + structSize > len) {
      break;
    }
    offset += structSize;
    if (kif->kf_fd < 0) {
      continue;
    }
    ++count;
    std::string bucket;
    switch (kif->kf_type) {
    case KF_TYPE_SOCKET:
      bucket = "socket";
      break;
    case KF_TYPE_PIPE:
      bucket = "pipe";
      break;
    case KF_TYPE_KQUEUE:
      bucket = "kqueue";
      break;
    case KF_TYPE_EVENTFD:
      bucket = "eventfd";
      break;
    case KF_TYPE_TIMERFD:
      bucket = "timerfd";
      break;
    case KF_TYPE_INOTIFY:
      bucket = "inotify";
      break;
    case KF_TYPE_SHM:
      bucket = "shm";
      break;
    case KF_TYPE_FIFO:
      bucket = "fifo";
      break;
    case KF_TYPE_PTS:
      bucket = "pts";
      break;
    case KF_TYPE_VNODE:
    case KF_TYPE_DEV:
      if (structSize > kPathOffset) {
        const std::size_t maxPathLen = structSize - kPathOffset;
        const std::size_t pathLen = ::strnlen(kif->kf_path, maxPathLen);
        bucket = pathLen > 0 ? bucketTarget(std::string_view{kif->kf_path, pathLen}) : "vnode";
      } else {
        bucket = "vnode";
      }
      break;
    default:
      bucket = "other";
      break;
    }
    ++targetCounts[bucket];
  }

  std::vector<std::pair<std::string, std::size_t>> targets;
  targets.reserve(targetCounts.size());
  for (auto& [target, targetCount] : targetCounts) {
    targets.emplace_back(target, targetCount);
  }
  std::ranges::sort(targets, [](const auto& lhs, const auto& rhs) {
    if (lhs.second != rhs.second) {
      return lhs.second > rhs.second;
    }
    return lhs.first < rhs.first;
  });

  std::string out = std::format("open_fds={}, {}", count, limit);
  if (!targets.empty() && maxTargets > 0) {
    out += ", top_fd_targets=[";
    const std::size_t n = std::min(maxTargets, targets.size());
    for (std::size_t i = 0; i < n; ++i) {
      if (i != 0) {
        out += ", ";
      }
      out += std::format("{}={}", targets[i].first, targets[i].second);
    }
    out += ']';
  }
  return out;
}
