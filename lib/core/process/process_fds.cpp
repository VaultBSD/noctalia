#include "core/process/process_fds.h"

#include "core/log.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <format>
#include <string>
#include <string_view>
#include <sys/resource.h>
#ifdef __FreeBSD__
#include <sys/sysctl.h>
#include <sys/types.h>
#include <sys/user.h>
#endif
#include <unistd.h>
#include <unordered_map>
#include <vector>

namespace {

  constexpr Logger kLog("fdlimit");

#ifndef __FreeBSD__
  bool isFdName(const char* name) {
    if (name == nullptr || name[0] == '\0') {
      return false;
    }
    for (const char* p = name; *p != '\0'; ++p) {
      if (*p < '0' || *p > '9') {
        return false;
      }
    }
    return true;
  }
#endif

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

  std::string bucketTarget(std::string target) {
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
      return target;
    }
    // Unlinked files (shm pools, dmabuf format tables) carry random names, so each would be its own bucket of one and
    // never rank. Group them by directory instead.
    constexpr std::string_view kDeletedSuffix = " (deleted)";
    if (target.ends_with(kDeletedSuffix)) {
      const std::size_t slash = target.rfind('/');
      if (slash != std::string::npos) {
        return std::format("{}/*{}", std::string_view(target).substr(0, slash), kDeletedSuffix);
      }
    }
    if (target.size() > 120) {
      target.resize(117);
      target += "...";
    }
    return target;
  }

#ifndef __FreeBSD__
  std::string readFdTarget(const char* fdName) {
    const std::string path = std::string("/proc/self/fd/") + fdName;
    std::vector<char> buffer(512);
    while (true) {
      const ssize_t n = readlink(path.c_str(), buffer.data(), buffer.size() - 1);
      if (n < 0) {
        return std::format("readlink failed: {}", std::strerror(errno));
      }
      if (static_cast<std::size_t>(n) < buffer.size() - 1) {
        buffer[static_cast<std::size_t>(n)] = '\0';
        return std::string(buffer.data());
      }
      buffer.resize(buffer.size() * 2U);
      if (buffer.size() > 8192U) {
        return "<fd target too long>";
      }
    }
  }
#endif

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

#ifdef __FreeBSD__
  int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_FILEDESC, static_cast<int>(::getpid())};
  std::size_t len = 0;
  if (::sysctl(mib, 4, nullptr, &len, nullptr, 0) != 0 || len == 0) {
    return std::format("open_fds=unavailable (sysctl KERN_PROC_FILEDESC failed: {}), {}", std::strerror(errno), limit);
  }
  // Grow slightly in case a few descriptors open between sizing and fetching.
  len += len / 4 + sizeof(kinfo_file) * 4;
  std::vector<char> buffer(len);
  if (::sysctl(mib, 4, buffer.data(), &len, nullptr, 0) != 0) {
    return std::format("open_fds=unavailable (sysctl KERN_PROC_FILEDESC failed: {}), {}", std::strerror(errno), limit);
  }

  for (std::size_t offset = 0; offset + sizeof(int) <= len;) {
    const auto* kif = reinterpret_cast<const kinfo_file*>(buffer.data() + offset);
    if (kif->kf_structsize <= 0 || offset + static_cast<std::size_t>(kif->kf_structsize) > len) {
      break;
    }
    offset += static_cast<std::size_t>(kif->kf_structsize);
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
      bucket = kif->kf_path[0] != '\0' ? bucketTarget(kif->kf_path) : "vnode";
      break;
    default:
      bucket = "other";
      break;
    }
    ++targetCounts[bucket];
  }
#else
  DIR* dir = opendir("/proc/self/fd");
  if (dir == nullptr) {
    return std::format("open_fds=unavailable (opendir /proc/self/fd failed: {}), {}", std::strerror(errno), limit);
  }

  const int directoryFd = dirfd(dir);
  while (dirent* entry = readdir(dir)) {
    if (!isFdName(entry->d_name)) {
      continue;
    }
    char* end = nullptr;
    const long fdNumber = std::strtol(entry->d_name, &end, 10);
    if (end != nullptr && *end == '\0' && fdNumber == directoryFd) {
      continue;
    }
    ++count;
    ++targetCounts[bucketTarget(readFdTarget(entry->d_name))];
  }
  closedir(dir);
#endif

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
