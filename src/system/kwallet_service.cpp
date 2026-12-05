#include "system/kwallet_service.h"

#include "core/log.h"
#include "security/secure_buffer.h"
#include "system/freedesktop_key_file.h"
#include "system/process.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <optional>
#include <ranges>
#include <sdbus-c++/sdbus-c++.h>
#include <sodium.h>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <system_error>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

extern char** environ;

namespace noctalia::kwallet {
  namespace {

    constexpr Logger kLog("kwallet");
    constexpr std::string_view kDefaultWalletName = "kdewallet";
    constexpr auto kDbusTimeout = std::chrono::milliseconds(1500);
    constexpr auto kMinPollInterval = std::chrono::milliseconds(5);

    constexpr std::array<std::string_view, 15> kAllowedEnvExact = {
        "DBUS_SESSION_BUS_ADDRESS",
        "WAYLAND_DISPLAY",
        "DISPLAY",
        "XDG_RUNTIME_DIR",
        "XDG_DATA_HOME",
        "XDG_CONFIG_HOME",
        "XDG_CACHE_HOME",
        "XDG_STATE_HOME",
        "XDG_SESSION_TYPE",
        "XDG_CURRENT_DESKTOP",
        "HOME",
        "USER",
        "LOGNAME",
        "PATH",
        "LANG",
    };

    class ScopedFd {
    public:
      ScopedFd() = default;
      explicit ScopedFd(int fd) noexcept : m_fd(fd) {}
      ~ScopedFd() { reset(); }

      ScopedFd(const ScopedFd&) = delete;
      ScopedFd& operator=(const ScopedFd&) = delete;

      ScopedFd(ScopedFd&& other) noexcept : m_fd(std::exchange(other.m_fd, -1)) {}
      ScopedFd& operator=(ScopedFd&& other) noexcept {
        if (this != &other) {
          reset();
          m_fd = std::exchange(other.m_fd, -1);
        }
        return *this;
      }

      [[nodiscard]] bool valid() const noexcept { return m_fd >= 0; }
      [[nodiscard]] int get() const noexcept { return m_fd; }

      void reset(int newFd = -1) noexcept {
        if (m_fd >= 0) {
          ::close(m_fd);
        }
        m_fd = newFd;
      }

      [[nodiscard]] int release() noexcept { return std::exchange(m_fd, -1); }

    private:
      int m_fd = -1;
    };

    class ScopedSocketCleanup {
    public:
      explicit ScopedSocketCleanup(std::string path) : m_path(std::move(path)) {}
      ~ScopedSocketCleanup() {
        if (!m_path.empty()) {
          ::unlink(m_path.c_str());
        }
      }

      ScopedSocketCleanup(const ScopedSocketCleanup&) = delete;
      ScopedSocketCleanup& operator=(const ScopedSocketCleanup&) = delete;

    private:
      std::string m_path;
    };

    template <typename Fn> class ScopeGuard {
    public:
      explicit ScopeGuard(Fn fn) noexcept : m_fn(std::move(fn)) {}
      ~ScopeGuard() { m_fn(); }

      ScopeGuard(const ScopeGuard&) = delete;
      ScopeGuard& operator=(const ScopeGuard&) = delete;

    private:
      Fn m_fn;
    };

    void writePipeOrIgnore(int fd, const void* data, std::size_t len) noexcept {
      const auto* ptr = static_cast<const std::uint8_t*>(data);
      std::size_t remaining = len;
      while (remaining > 0) {
        const ssize_t n = ::write(fd, ptr, remaining);
        if (n > 0) {
          ptr += static_cast<std::size_t>(n);
          remaining -= static_cast<std::size_t>(n);
        } else if (n == 0 || errno != EINTR) {
          return;
        }
      }
    }

    bool writeAllFd(int fd, const void* data, std::size_t len) noexcept {
      const auto* ptr = static_cast<const std::uint8_t*>(data);
      std::size_t remaining = len;
      while (remaining > 0) {
        const ssize_t n = ::write(fd, ptr, remaining);
        if (n > 0) {
          ptr += static_cast<std::size_t>(n);
          remaining -= static_cast<std::size_t>(n);
        } else if (n < 0 && errno == EINTR) {
          continue;
        } else {
          return false;
        }
      }
      return true;
    }

    bool writeHashIgnoringSigpipe(int fd, const std::array<std::uint8_t, kKwalletKeySize>& hash) noexcept {
      sigset_t pipeMask{};
      sigset_t previousMask{};
      sigset_t pendingMask{};
      if (::sigemptyset(&pipeMask) != 0
          || ::sigaddset(&pipeMask, SIGPIPE) != 0
          || ::pthread_sigmask(SIG_BLOCK, &pipeMask, &previousMask) != 0) {
        return false;
      }

      if (::sigpending(&pendingMask) != 0) {
        (void)::pthread_sigmask(SIG_SETMASK, &previousMask, nullptr);
        return false;
      }
      const int wasPending = ::sigismember(&pendingMask, SIGPIPE);
      if (wasPending < 0) {
        (void)::pthread_sigmask(SIG_SETMASK, &previousMask, nullptr);
        return false;
      }

      errno = 0;
      const bool sent = writeAllFd(fd, hash.data(), hash.size());
      const int writeError = errno;

      bool restoreSafe = true;
      if (!sent && writeError == EPIPE && wasPending == 0) {
        const timespec timeout{};
        int receivedSignal = -1;
        do {
          receivedSignal = ::sigtimedwait(&pipeMask, nullptr, &timeout);
        } while (receivedSignal < 0 && errno == EINTR);
        restoreSafe = receivedSignal == SIGPIPE || (receivedSignal < 0 && errno == EAGAIN);
      }

      if (!restoreSafe || ::pthread_sigmask(SIG_SETMASK, &previousMask, nullptr) != 0) {
        return false;
      }
      return sent;
    }

    bool isAllowedEnvKey(std::string_view key) noexcept {
      if (key.empty()) {
        return false;
      }
      if (std::ranges::contains(kAllowedEnvExact, key)) {
        return true;
      }
      return key.starts_with("LC_") || key.starts_with("QT_");
    }

    std::filesystem::path resolveEnvDir(const char* envName, std::string_view homeFallbackSuffix) {
      if (const char* value = std::getenv(envName); value != nullptr && value[0] != '\0') {
        return std::filesystem::path(value);
      }
      if (!homeFallbackSuffix.empty()) {
        if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
          return std::filesystem::path(home) / homeFallbackSuffix;
        }
      }
      return {};
    }

    std::filesystem::path resolveXdgConfigHome() { return resolveEnvDir("XDG_CONFIG_HOME", ".config"); }

    std::filesystem::path resolveXdgDataHome() { return resolveEnvDir("XDG_DATA_HOME", ".local/share"); }

    std::filesystem::path resolveRuntimeDir() { return resolveEnvDir("XDG_RUNTIME_DIR", {}); }

    std::optional<std::filesystem::path>
    resolveSaltPath(const KwalletUnlockOptions& opts, std::string_view walletName) {
      if (opts.saltPath.has_value()) {
        return opts.saltPath;
      }
      const std::filesystem::path dataHome = opts.xdgDataHome.has_value() ? *opts.xdgDataHome : resolveXdgDataHome();
      if (dataHome.empty()) {
        return std::nullopt;
      }
      const std::filesystem::path kwalletDir = dataHome / "kwalletd";
      std::filesystem::path primary = kwalletDir / (std::string(walletName) + ".salt");
      std::error_code ec;
      if (std::filesystem::exists(primary, ec) && !ec) {
        return primary;
      }
      if (walletName != kDefaultWalletName) {
        std::filesystem::path fallback = kwalletDir / (std::string(kDefaultWalletName) + ".salt");
        ec.clear();
        if (std::filesystem::exists(fallback, ec) && !ec) {
          return fallback;
        }
      }
      return primary;
    }

    bool nameHasOwner(sdbus::IConnection& connection, const std::string& busName) {
      auto dbus = sdbus::createProxy(
          connection, sdbus::ServiceName{"org.freedesktop.DBus"}, sdbus::ObjectPath{"/org/freedesktop/DBus"}
      );
      bool hasOwner = false;
      dbus->callMethod("NameHasOwner")
          .onInterface("org.freedesktop.DBus")
          .withTimeout(kDbusTimeout)
          .withArguments(busName)
          .storeResultsTo(hasOwner);
      return hasOwner;
    }

    bool ensurePrivateDir(const std::filesystem::path& dir) noexcept {
      if (::mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST) {
        return false;
      }
      const ScopedFd dirFd(::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
      if (!dirFd.valid()) {
        return false;
      }
      struct stat st{};
      if (::fstat(dirFd.get(), &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != ::geteuid()) {
        return false;
      }
      if ((st.st_mode & 0777) != 0700 && ::fchmod(dirFd.get(), 0700) != 0) {
        return false;
      }
      return true;
    }

    [[nodiscard]] bool spawnKwalletPamLogin(
        const std::filesystem::path& daemonPath, int readFd, int listenFd, std::string_view pamSocketPath
    ) {
      int execStatusPipe[2] = {-1, -1};
      if (::pipe2(execStatusPipe, O_CLOEXEC) != 0) {
        return false;
      }
      ScopedFd statusRead(execStatusPipe[0]);
      ScopedFd statusWrite(execStatusPipe[1]);

      const std::string daemonStr = daemonPath.string();
      std::vector<std::string> envStorage;
      if (::environ != nullptr) {
        for (std::size_t i = 0; ::environ[i] != nullptr; ++i) {
          const std::string_view entry(::environ[i]);
          if (entry.starts_with("PAM_KWALLET5_LOGIN=")) {
            continue;
          }
          envStorage.emplace_back(entry);
        }
      }
      envStorage.push_back(std::string("PAM_KWALLET5_LOGIN=") + std::string(pamSocketPath));
      std::vector<char*> envp;
      envp.reserve(envStorage.size() + 1);
      for (auto& item : envStorage) {
        envp.push_back(item.data());
      }
      envp.push_back(nullptr);

      const long rawMaxFd = ::sysconf(_SC_OPEN_MAX);
      const long maxFd = std::clamp<long>(rawMaxFd > 0 ? rawMaxFd : 1024L, 256L, 65536L);

      const pid_t intermediate = ::fork();
      if (intermediate < 0) {
        return false;
      }

      if (intermediate > 0) {
        statusWrite.reset();
        int status = 0;
        pid_t waited = -1;
        do {
          waited = ::waitpid(intermediate, &status, 0);
        } while (waited < 0 && errno == EINTR);
        if (waited != intermediate || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
          return false;
        }
        std::array<std::uint8_t, sizeof(int)> errnoBuf{};
        std::size_t totalRead = 0;
        while (totalRead < errnoBuf.size()) {
          const ssize_t n = ::read(statusRead.get(), errnoBuf.data() + totalRead, errnoBuf.size() - totalRead);
          if (n > 0) {
            totalRead += static_cast<std::size_t>(n);
          } else if (n == 0) {
            break;
          } else if (errno != EINTR) {
            kLog.warn("failed to execute '{}': exec status read failed: {}", daemonStr, std::strerror(errno));
            return false;
          }
        }
        if (totalRead == 0) {
          return true;
        }
        if (totalRead == errnoBuf.size()) {
          int execErrno = 0;
          std::memcpy(&execErrno, errnoBuf.data(), sizeof(execErrno));
          kLog.warn("failed to execute '{}': {}", daemonStr, std::strerror(execErrno));
        } else {
          kLog.warn("failed to execute '{}': exec status unavailable", daemonStr);
        }
        return false;
      }

      // Intermediate child: detach session and double-fork so noctalia never reaps ksecretd.
      statusRead.reset();
      if (::setsid() < 0) {
        ::_exit(1);
      }
      const pid_t worker = ::fork();
      if (worker < 0) {
        ::_exit(1);
      }
      if (worker > 0) {
        ::_exit(0);
      }

      // Grandchild: duplicate required FDs above 5 before redirecting stdio and closing others.
      const int tmpRead = ::fcntl(readFd, F_DUPFD_CLOEXEC, 6);
      const int tmpListen = ::fcntl(listenFd, F_DUPFD_CLOEXEC, 6);
      const int tmpStatus = ::fcntl(statusWrite.get(), F_DUPFD_CLOEXEC, 6);
      if (tmpRead < 6 || tmpListen < 6 || tmpStatus < 6) {
        const int err = errno != 0 ? errno : EBADF;
        writePipeOrIgnore(statusWrite.get(), &err, sizeof(err));
        ::_exit(126);
      }

      const int devnull = ::open("/dev/null", O_RDWR | O_CLOEXEC);
      if (devnull >= 0) {
        ::dup2(devnull, STDIN_FILENO);
        ::dup2(devnull, STDOUT_FILENO);
        ::dup2(devnull, STDERR_FILENO);
        if (devnull > STDERR_FILENO) {
          ::close(devnull);
        }
      }

      if (::dup2(tmpRead, 3) != 3
          || ::dup2(tmpListen, 4) != 4
          || ::dup2(tmpStatus, 5) != 5
          || ::fcntl(5, F_SETFD, FD_CLOEXEC) != 0) {
        const int err = errno != 0 ? errno : EBADF;
        writePipeOrIgnore(tmpStatus, &err, sizeof(err));
        ::_exit(126);
      }

#if defined(__linux__) || defined(__FreeBSD__)
      if (::close_range(6, ~0U, 0) != 0) {
        for (int fd = 6; fd < static_cast<int>(maxFd); ++fd) {
          ::close(fd);
        }
      }
#else
      for (int fd = 6; fd < static_cast<int>(maxFd); ++fd) {
        ::close(fd);
      }
#endif

      char arg0Buf[4096];
      if (daemonStr.size() >= sizeof(arg0Buf)) {
        const int err = ENAMETOOLONG;
        writePipeOrIgnore(5, &err, sizeof(err));
        ::_exit(126);
      }
      std::memcpy(arg0Buf, daemonStr.c_str(), daemonStr.size() + 1);
      char arg1[] = "--pam-login";
      char arg2[] = "3";
      char arg3[] = "4";
      char* const argv[] = {arg0Buf, arg1, arg2, arg3, nullptr};

      ::execve(daemonStr.c_str(), argv, envp.data());
      const int err = errno;
      writePipeOrIgnore(5, &err, sizeof(err));
      ::close(5);
      ::_exit(127);
    }

  } // namespace

  std::array<std::uint8_t, kKwalletKeySize>
  deriveKwalletPbkdf2Sha512(std::string_view password, const std::array<std::uint8_t, kKwalletKeySize>& salt) {
    (void)security::initializeSecurityPrimitives();
    static_assert(crypto_auth_hmacsha512_BYTES == 64);

    crypto_auth_hmacsha512_state baseState{};
    crypto_auth_hmacsha512_state state{};
    std::array<std::uint8_t, crypto_auth_hmacsha512_BYTES> u{};
    std::array<std::uint8_t, crypto_auth_hmacsha512_BYTES> t{};
    ScopeGuard wipeGuard([&] noexcept {
      sodium_memzero(u.data(), u.size());
      sodium_memzero(t.data(), t.size());
      sodium_memzero(&state, sizeof(state));
      sodium_memzero(&baseState, sizeof(baseState));
    });

    const auto* keyBytes = password.empty() ? nullptr : reinterpret_cast<const unsigned char*>(password.data());
    crypto_auth_hmacsha512_init(&baseState, keyBytes, password.size());

    // Block 1 (big-endian 1): 56-byte dkLen fits inside a single 64-byte SHA-512 block.
    constexpr std::array<std::uint8_t, 4> kBlockIndex = {0x00, 0x00, 0x00, 0x01};
    state = baseState;
    crypto_auth_hmacsha512_update(&state, salt.data(), salt.size());
    crypto_auth_hmacsha512_update(&state, kBlockIndex.data(), kBlockIndex.size());
    crypto_auth_hmacsha512_final(&state, u.data());
    t = u;

    for (std::uint32_t iter = 1; iter < kKwalletPbkdf2Iterations; ++iter) {
      state = baseState;
      crypto_auth_hmacsha512_update(&state, u.data(), u.size());
      crypto_auth_hmacsha512_final(&state, u.data());
      for (std::size_t j = 0; j < kKwalletKeySize; ++j) {
        t[j] ^= u[j];
      }
    }

    std::array<std::uint8_t, kKwalletKeySize> derived{};
    std::copy_n(t.begin(), kKwalletKeySize, derived.begin());
    return derived;
  }

  bool isValidKwalletName(std::string_view name) noexcept {
    if (name.empty() || name == "." || name == "..") {
      return false;
    }
    if (name.contains('/') || name.contains('\\')) {
      return false;
    }
    bool allSpaces = true;
    for (const char ch : name) {
      const auto byte = static_cast<unsigned char>(ch);
      if (byte < 0x20U || byte == 0x7FU) {
        return false;
      }
      if (ch != ' ') {
        allSpaces = false;
      }
    }
    return !allSpaces;
  }

  std::string resolveDefaultKwalletName(const std::filesystem::path& xdgConfigHome) {
    if (xdgConfigHome.empty()) {
      return std::string(kDefaultWalletName);
    }
    const auto parsed = freedesktop::parseKeyFile(xdgConfigHome / "kwalletrc");
    if (!parsed.has_value()) {
      return std::string(kDefaultWalletName);
    }
    const auto value = parsed->file.value("Wallet", "Default Wallet");
    if (!value.has_value() || !isValidKwalletName(*value)) {
      return std::string(kDefaultWalletName);
    }
    return std::string(*value);
  }

  std::optional<std::array<std::uint8_t, kKwalletKeySize>> readKwalletSalt(const std::filesystem::path& saltPath) {
    if (saltPath.empty()) {
      return std::nullopt;
    }
    const ScopedFd fd(::open(saltPath.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK));
    if (!fd.valid()) {
      return std::nullopt;
    }
    struct stat st{};
    if (::fstat(fd.get(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size != static_cast<off_t>(kKwalletKeySize)) {
      return std::nullopt;
    }

    std::array<std::uint8_t, kKwalletKeySize> salt{};
    std::size_t totalRead = 0;
    while (totalRead < salt.size()) {
      const ssize_t n = ::read(fd.get(), salt.data() + totalRead, salt.size() - totalRead);
      if (n > 0) {
        totalRead += static_cast<std::size_t>(n);
      } else if (n == 0) {
        return std::nullopt;
      } else if (errno != EINTR) {
        return std::nullopt;
      }
    }

    std::uint8_t trailing = 0;
    for (;;) {
      const ssize_t n = ::read(fd.get(), &trailing, 1);
      if (n == 0) {
        break;
      }
      if (n > 0 || errno != EINTR) {
        return std::nullopt;
      }
    }
    return salt;
  }

  std::optional<std::filesystem::path> findKwalletDaemonBinary(const std::vector<std::filesystem::path>& searchDirs) {
    std::vector<std::filesystem::path> dirs = searchDirs;
    if (dirs.empty()) {
      if (const char* pathEnv = std::getenv("PATH"); pathEnv != nullptr && pathEnv[0] != '\0') {
        std::string_view remaining(pathEnv);
        while (!remaining.empty()) {
          const std::size_t colon = remaining.find(':');
          const std::string_view part = colon == std::string_view::npos ? remaining : remaining.substr(0, colon);
          if (!part.empty()) {
            dirs.emplace_back(part);
          }
          if (colon == std::string_view::npos) {
            break;
          }
          remaining.remove_prefix(colon + 1);
        }
      }
      for (const std::string_view fallbackDir : {"/usr/local/bin", "/usr/bin"}) {
        const std::filesystem::path path(fallbackDir);
        if (!std::ranges::contains(dirs, path)) {
          dirs.push_back(path);
        }
      }
    }

    constexpr std::array<std::string_view, 3> kDaemonNames = {"ksecretd", "kwalletd6", "kwalletd5"};
    for (const std::string_view name : kDaemonNames) {
      for (const auto& dir : dirs) {
        if (dir.empty()) {
          continue;
        }
        std::filesystem::path candidate = dir / name;
        std::error_code ec;
        if (::access(candidate.c_str(), X_OK) == 0 && std::filesystem::is_regular_file(candidate, ec) && !ec) {
          return candidate;
        }
      }
    }
    return std::nullopt;
  }

  std::string buildPamEnvironmentBlock(const char* const* envp) {
    if (envp == nullptr) {
      return {};
    }
    std::string block;
    for (std::size_t i = 0; envp[i] != nullptr; ++i) {
      const std::string_view entry(envp[i]);
      const std::size_t eq = entry.find('=');
      if (eq == std::string_view::npos || eq == 0) {
        continue;
      }
      const std::string_view key = entry.substr(0, eq);
      const std::string_view value = entry.substr(eq + 1);
      if (!isAllowedEnvKey(key) || value.contains('\n') || value.contains('\r')) {
        continue;
      }
      block.append(entry);
      block.push_back('\n');
    }
    return block;
  }

  bool handoffPamKwalletSocket(std::string_view socketPath, std::string_view envBlock) {
    sockaddr_un addr{};
    if (socketPath.empty() || socketPath.size() >= sizeof(addr.sun_path)) {
      return false;
    }

    const ScopedFd sock(::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0));
    if (!sock.valid()) {
      return false;
    }

    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, socketPath.data(), socketPath.size());

    while (::connect(sock.get(), reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) < 0) {
      if (errno != EINTR) {
        return false;
      }
    }

    const char* ptr = envBlock.data();
    std::size_t remaining = envBlock.size();
    while (remaining > 0) {
      const ssize_t sent = ::send(sock.get(), ptr, remaining, MSG_NOSIGNAL);
      if (sent > 0) {
        ptr += static_cast<std::size_t>(sent);
        remaining -= static_cast<std::size_t>(sent);
      } else if (sent < 0 && errno == EINTR) {
        continue;
      } else {
        return false;
      }
    }

    (void)::shutdown(sock.get(), SHUT_WR);
    return true;
  }

  KwalletState queryKwalletLockState(std::string_view walletName) {
    try {
      auto connection = sdbus::createSessionBusConnection();
      const bool secretsOwned = nameHasOwner(*connection, "org.freedesktop.secrets");
      const bool kwalletd6Owned = nameHasOwner(*connection, "org.kde.kwalletd6");
      if (!secretsOwned && !kwalletd6Owned) {
        return KwalletState::NotRunning;
      }

      if (secretsOwned) {
        try {
          auto collectionProxy = sdbus::createProxy(
              *connection, sdbus::ServiceName{"org.freedesktop.secrets"},
              sdbus::ObjectPath{"/org/freedesktop/secrets/aliases/default"}
          );
          sdbus::Variant lockedValue;
          collectionProxy->callMethod("Get")
              .onInterface("org.freedesktop.DBus.Properties")
              .withTimeout(kDbusTimeout)
              .withArguments(std::string{"org.freedesktop.Secret.Collection"}, std::string{"Locked"})
              .storeResultsTo(lockedValue);
          return lockedValue.get<bool>() ? KwalletState::Locked : KwalletState::Unlocked;
        } catch (const sdbus::Error&) {
        }
      }

      if (kwalletd6Owned) {
        try {
          auto kwalletProxy = sdbus::createProxy(
              *connection, sdbus::ServiceName{"org.kde.kwalletd6"}, sdbus::ObjectPath{"/modules/kwalletd6"}
          );
          std::string targetWallet = isValidKwalletName(walletName) ? std::string(walletName) : std::string{};
          if (targetWallet.empty()) {
            try {
              kwalletProxy->callMethod("localWallet")
                  .onInterface("org.kde.KWallet")
                  .withTimeout(kDbusTimeout)
                  .storeResultsTo(targetWallet);
            } catch (const sdbus::Error&) {
              targetWallet.clear();
            }
          }
          if (!isValidKwalletName(targetWallet)) {
            targetWallet = resolveDefaultKwalletName(resolveXdgConfigHome());
          }
          bool open = false;
          kwalletProxy->callMethod("isOpen")
              .onInterface("org.kde.KWallet")
              .withTimeout(kDbusTimeout)
              .withArguments(targetWallet)
              .storeResultsTo(open);
          return open ? KwalletState::Unlocked : KwalletState::Locked;
        } catch (const sdbus::Error&) {
        }
      }

      return KwalletState::Unknown;
    } catch (const std::exception&) {
      return KwalletState::Unknown;
    }
  }

  bool startKwalletSession() {
    if (const char* pamSocket = std::getenv("PAM_KWALLET5_LOGIN"); pamSocket != nullptr && pamSocket[0] != '\0') {
      std::error_code ec;
      const auto status = std::filesystem::status(pamSocket, ec);
      if (!ec && std::filesystem::is_socket(status)) {
        const std::string envBlock = buildPamEnvironmentBlock(::environ);
        if (handoffPamKwalletSocket(pamSocket, envBlock)) {
          kLog.info("forwarded session environment to PAM KWallet socket");
          return true;
        }
        kLog.warn("failed to forward session environment to PAM_KWALLET5_LOGIN socket");
      }
    }

    const std::string defaultWallet = resolveDefaultKwalletName(resolveXdgConfigHome());
    if (queryKwalletLockState(defaultWallet) != KwalletState::NotRunning) {
      return true;
    }

    const auto daemon = findKwalletDaemonBinary();
    if (!daemon.has_value()) {
      kLog.debug("no KWallet daemon binary found for autostart");
      return false;
    }

    if (!process::runAsync(std::vector<std::string>{daemon->string()})) {
      kLog.warn("failed to spawn KWallet daemon '{}'", daemon->string());
      return false;
    }
    kLog.info("started KWallet daemon '{}'", daemon->string());
    return true;
  }

  bool lockKwalletOnSessionBus() {
    try {
      auto connection = sdbus::createSessionBusConnection();
      const bool secretsOwned = nameHasOwner(*connection, "org.freedesktop.secrets");
      const bool kwalletd6Owned = nameHasOwner(*connection, "org.kde.kwalletd6");
      if (!secretsOwned && !kwalletd6Owned) {
        return true;
      }

      bool ok = true;
      if (secretsOwned) {
        try {
          auto serviceProxy = sdbus::createProxy(
              *connection, sdbus::ServiceName{"org.freedesktop.secrets"}, sdbus::ObjectPath{"/org/freedesktop/secrets"}
          );
          sdbus::ObjectPath targetPath{"/org/freedesktop/secrets/aliases/default"};
          try {
            sdbus::ObjectPath aliased;
            serviceProxy->callMethod("ReadAlias")
                .onInterface("org.freedesktop.Secret.Service")
                .withTimeout(kDbusTimeout)
                .withArguments(std::string{"default"})
                .storeResultsTo(aliased);
            if (!aliased.empty() && aliased != "/") {
              targetPath = std::move(aliased);
            }
          } catch (const sdbus::Error&) {
          }
          serviceProxy->callMethod("Lock")
              .onInterface("org.freedesktop.Secret.Service")
              .withTimeout(kDbusTimeout)
              .withArguments(std::vector<sdbus::ObjectPath>{targetPath});
        } catch (const sdbus::Error& e) {
          kLog.warn("failed to lock Secret Service default collection: {}", e.what());
          ok = false;
        }
      }

      if (kwalletd6Owned) {
        try {
          auto kwalletProxy = sdbus::createProxy(
              *connection, sdbus::ServiceName{"org.kde.kwalletd6"}, sdbus::ObjectPath{"/modules/kwalletd6"}
          );
          kwalletProxy->callMethod("closeAllWallets").onInterface("org.kde.KWallet").withTimeout(kDbusTimeout);
        } catch (const sdbus::Error& e) {
          kLog.warn("failed to close KWallet wallets: {}", e.what());
          ok = false;
        }
      }
      return ok;
    } catch (const std::exception& e) {
      kLog.warn("failed to lock KWallet on session bus: {}", e.what());
      return false;
    }
  }

  bool unlockKwalletWithPassword(std::string_view password, const KwalletUnlockOptions& opts) {
    if (password.empty()) {
      return false;
    }

    const std::filesystem::path configHome =
        opts.xdgConfigHome.has_value() ? *opts.xdgConfigHome : resolveXdgConfigHome();
    const std::string walletName = resolveDefaultKwalletName(configHome);

    const auto stateQuery = [&] -> KwalletState {
      if (opts.queryState) {
        return opts.queryState();
      }
      return queryKwalletLockState(walletName);
    };

    if (stateQuery() == KwalletState::Unlocked) {
      return true;
    }

    const auto saltPath = resolveSaltPath(opts, walletName);
    if (!saltPath.has_value()) {
      return false;
    }
    const auto salt = readKwalletSalt(*saltPath);
    if (!salt.has_value()) {
      kLog.debug("cannot unlock KWallet: readable 56-byte salt missing at '{}'", saltPath->string());
      return false;
    }

    std::optional<std::filesystem::path> daemonPath = opts.daemonPath;
    if (daemonPath.has_value()) {
      std::error_code ec;
      if (::access(daemonPath->c_str(), X_OK) != 0 || !std::filesystem::is_regular_file(*daemonPath, ec) || ec) {
        return false;
      }
    } else {
      daemonPath = findKwalletDaemonBinary();
      if (!daemonPath.has_value()) {
        kLog.debug("cannot unlock KWallet: no daemon binary found");
        return false;
      }
    }

    const std::filesystem::path runtimeDir = opts.runtimeDir.has_value() ? *opts.runtimeDir : resolveRuntimeDir();
    if (runtimeDir.empty()) {
      return false;
    }
    const std::filesystem::path socketDir = runtimeDir / "noctalia-kwallet";
    if (!ensurePrivateDir(socketDir)) {
      kLog.warn("cannot unlock KWallet: private socket dir '{}' unavailable", socketDir.string());
      return false;
    }

    static std::atomic<std::uint64_t> s_socketCounter{0};
    const std::uint64_t seq = s_socketCounter.fetch_add(1, std::memory_order_relaxed);
    const std::string socketPath = (socketDir / std::format("pam-{}-{}.sock", ::getpid(), seq)).string();

    sockaddr_un addr{};
    if (socketPath.empty() || socketPath.size() >= sizeof(addr.sun_path)) {
      return false;
    }

    ::unlink(socketPath.c_str());
    ScopedSocketCleanup socketCleanup(socketPath);

    ScopedFd listenFd(::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0));
    if (!listenFd.valid()) {
      return false;
    }
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, socketPath.data(), socketPath.size());
    if (::bind(listenFd.get(), reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0
        || ::chmod(socketPath.c_str(), 0600) != 0
        || ::listen(listenFd.get(), 5) != 0) {
      return false;
    }

    int hashPipe[2] = {-1, -1};
    if (::pipe2(hashPipe, O_CLOEXEC) != 0) {
      return false;
    }
    ScopedFd hashRead(hashPipe[0]);
    ScopedFd hashWrite(hashPipe[1]);

    auto hash = deriveKwalletPbkdf2Sha512(password, *salt);
    ScopeGuard wipeHash([&] noexcept { sodium_memzero(hash.data(), hash.size()); });

    if (!spawnKwalletPamLogin(*daemonPath, hashRead.get(), listenFd.get(), socketPath)) {
      return false;
    }

    hashRead.reset();
    listenFd.reset();

    const bool hashSent = writeHashIgnoringSigpipe(hashWrite.get(), hash);
    sodium_memzero(hash.data(), hash.size());
    hashWrite.reset();
    if (!hashSent) {
      return false;
    }

    const std::string envBlock = opts.envBlock.has_value() ? *opts.envBlock : buildPamEnvironmentBlock(::environ);
    if (!handoffPamKwalletSocket(socketPath, envBlock)) {
      return false;
    }

    const auto pollInterval = std::max(opts.dbusPollInterval, kMinPollInterval);
    const auto deadline =
        std::chrono::steady_clock::now() + std::max(opts.dbusPollTimeout, std::chrono::milliseconds(0));
    for (;;) {
      if (stateQuery() == KwalletState::Unlocked) {
        return true;
      }
      const auto now = std::chrono::steady_clock::now();
      if (now >= deadline) {
        return false;
      }
      const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
      std::this_thread::sleep_for(std::min(pollInterval, remaining));
    }
  }

} // namespace noctalia::kwallet
