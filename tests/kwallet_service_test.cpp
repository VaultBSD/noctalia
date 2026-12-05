#include "system/kwallet_service.h"
#include "tests/test_check.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

  class TempDir {
  public:
    explicit TempDir(std::string_view prefix) {
      std::string tmpl = (std::filesystem::temp_directory_path() / (std::string(prefix) + "-XXXXXX")).string();
      char* created = ::mkdtemp(tmpl.data());
      TEST_CHECK(created != nullptr);
      m_path = created;
    }

    ~TempDir() {
      std::error_code ec;
      std::filesystem::remove_all(m_path, ec);
    }

    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    const std::filesystem::path& path() const noexcept { return m_path; }

  private:
    std::filesystem::path m_path;
  };

  std::optional<int> parseFdArg(std::string_view arg) {
    int fd = -1;
    const auto* begin = arg.data();
    const auto* end = begin + arg.size();
    const auto [ptr, ec] = std::from_chars(begin, end, fd);
    if (ec != std::errc{} || ptr != end || fd < 0) {
      return std::nullopt;
    }
    return fd;
  }

  void writeBinaryFile(const std::filesystem::path& path, const void* data, std::size_t size) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    TEST_CHECK(out.is_open());
    out.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
    out.close();
    TEST_CHECK(out.good());
  }

  void writeTextFile(const std::filesystem::path& path, std::string_view text) {
    writeBinaryFile(path, text.data(), text.size());
  }

  std::string readTextFile(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    TEST_CHECK(in.is_open());
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  }

  std::vector<std::uint8_t> readBinaryFile(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    TEST_CHECK(in.is_open());
    std::vector<std::uint8_t> out;
    char ch = 0;
    while (in.get(ch)) {
      out.push_back(static_cast<std::uint8_t>(ch));
    }
    return out;
  }

  void createExecutableFile(const std::filesystem::path& path) {
    writeTextFile(path, "#!/bin/sh\nexit 0\n");
    TEST_CHECK(::chmod(path.c_str(), 0755) == 0);
  }

  std::filesystem::path selfExecutablePath(const char* argv0) {
    std::error_code ec;
    std::filesystem::path procExe = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (!ec && !procExe.empty()) {
      return procExe;
    }
    return std::filesystem::weakly_canonical(argv0, ec);
  }

  int runMockPamLoginDaemon(int argc, char* argv[]) {
    if (argc != 4) {
      return 2;
    }
    const char* outDirEnv = std::getenv("NOCTALIA_KWALLET_MOCK_OUT_DIR");
    if (outDirEnv == nullptr || outDirEnv[0] == '\0') {
      return 3;
    }
    const std::filesystem::path outDir(outDirEnv);

    const char* modeEnv = std::getenv("NOCTALIA_KWALLET_MOCK_MODE");
    const std::string_view mode = modeEnv != nullptr ? std::string_view(modeEnv) : std::string_view("ok");
    if (mode == "early-exit") {
      return 1;
    }

    const auto rfd = parseFdArg(argv[2]);
    const auto sfd = parseFdArg(argv[3]);
    if (!rfd.has_value() || !sfd.has_value()) {
      return 4;
    }

    {
      std::ofstream argvFile(outDir / "argv.txt", std::ios::trunc);
      for (int i = 1; i < argc; ++i) {
        argvFile << argv[i] << '\n';
      }
    }

    if (const char* pamSocketEnv = std::getenv("PAM_KWALLET5_LOGIN"); pamSocketEnv != nullptr) {
      std::ofstream pamSocketFile(outDir / "pam_socket.txt", std::ios::trunc);
      pamSocketFile << pamSocketEnv;
    }

    std::array<std::uint8_t, noctalia::kwallet::kKwalletKeySize> hash{};
    std::size_t hashRead = 0;
    while (hashRead < hash.size()) {
      const ssize_t n = ::read(*rfd, hash.data() + hashRead, hash.size() - hashRead);
      if (n > 0) {
        hashRead += static_cast<std::size_t>(n);
      } else if (n < 0 && errno == EINTR) {
        continue;
      } else {
        return 5;
      }
    }
    std::uint8_t extra = 0;
    if (::read(*rfd, &extra, 1) != 0) {
      return 6;
    }
    ::close(*rfd);

    {
      std::ofstream hashFile(outDir / "hash.bin", std::ios::binary | std::ios::trunc);
      hashFile.write(reinterpret_cast<const char*>(hash.data()), static_cast<std::streamsize>(hash.size()));
    }

    int clientFd = -1;
    do {
      clientFd = ::accept(*sfd, nullptr, nullptr);
    } while (clientFd < 0 && errno == EINTR);
    if (clientFd < 0) {
      return 7;
    }

    std::string envReceived;
    char buf[1024];
    for (;;) {
      const ssize_t n = ::read(clientFd, buf, sizeof(buf));
      if (n > 0) {
        envReceived.append(buf, static_cast<std::size_t>(n));
      } else if (n == 0) {
        break;
      } else if (errno != EINTR) {
        ::close(clientFd);
        return 8;
      }
    }
    ::close(clientFd);
    ::close(*sfd);

    {
      std::ofstream envFile(outDir / "env.txt", std::ios::binary | std::ios::trunc);
      envFile.write(envReceived.data(), static_cast<std::streamsize>(envReceived.size()));
    }

    const std::filesystem::path readyTmp = outDir / "ready.tmp";
    const std::filesystem::path readyPath = outDir / "ready";
    {
      std::ofstream readyFile(readyTmp, std::ios::trunc);
      readyFile << "ok\n";
    }
    std::error_code ec;
    std::filesystem::rename(readyTmp, readyPath, ec);
    return ec ? 9 : 0;
  }

  void testPbkdf2Sha512Vector() {
    std::array<std::uint8_t, noctalia::kwallet::kKwalletKeySize> salt{};
    for (std::size_t i = 0; i < salt.size(); ++i) {
      salt[i] = static_cast<std::uint8_t>(i);
    }
    constexpr std::array<std::uint8_t, noctalia::kwallet::kKwalletKeySize> kExpected = {
        0x0E, 0x93, 0xDE, 0x24, 0xBC, 0x41, 0xCB, 0x74, 0xE1, 0xE7, 0x9C, 0x6D, 0x9C, 0xD9,
        0x26, 0x00, 0x1C, 0x9F, 0x4B, 0x53, 0xF3, 0x77, 0xDF, 0xA5, 0x65, 0xC4, 0xFA, 0xEC,
        0xF5, 0xB9, 0x1E, 0x39, 0xBF, 0x2C, 0x79, 0xF5, 0xE5, 0x11, 0xB8, 0x44, 0x34, 0xB3,
        0xD0, 0xC3, 0x22, 0xA8, 0x51, 0xA3, 0xAB, 0xB6, 0xBC, 0x9F, 0x54, 0x7F, 0x38, 0x89,
    };
    const auto actual = noctalia::kwallet::deriveKwalletPbkdf2Sha512("correct horse battery staple", salt);
    TEST_CHECK(actual == kExpected);

    // Also exercise key > HMAC-SHA512 block size (128 bytes).
    const std::string longPassword(200, 'x');
    std::array<std::uint8_t, noctalia::kwallet::kKwalletKeySize> salt2{};
    for (std::size_t i = 0; i < salt2.size(); ++i) {
      salt2[i] = static_cast<std::uint8_t>((i * 7U + 3U) & 0xFFU);
    }
    constexpr std::array<std::uint8_t, noctalia::kwallet::kKwalletKeySize> kExpectedLong = {
        0x12, 0xB1, 0xEF, 0x65, 0x38, 0xAC, 0x01, 0xF1, 0xD5, 0xB3, 0x75, 0x3C, 0xBB, 0x43,
        0x78, 0x0C, 0x9E, 0xAC, 0xC3, 0x37, 0x4A, 0x60, 0x07, 0xF5, 0xE5, 0x21, 0xC7, 0x9B,
        0xE2, 0xCD, 0xAA, 0x3D, 0x6A, 0xE0, 0x64, 0xF4, 0x3F, 0x71, 0xE2, 0x11, 0x76, 0xF8,
        0x05, 0x00, 0x72, 0xE3, 0x4C, 0x51, 0xF8, 0x85, 0x0A, 0xDF, 0xAE, 0x18, 0x94, 0xC5,
    };
    TEST_CHECK(noctalia::kwallet::deriveKwalletPbkdf2Sha512(longPassword, salt2) == kExpectedLong);
  }

  void testResolveDefaultWalletName() {
    TEST_CHECK(noctalia::kwallet::isValidKwalletName("kdewallet"));
    TEST_CHECK(noctalia::kwallet::isValidKwalletName("My Wallet"));
    TEST_CHECK(!noctalia::kwallet::isValidKwalletName(""));
    TEST_CHECK(!noctalia::kwallet::isValidKwalletName("   "));
    TEST_CHECK(!noctalia::kwallet::isValidKwalletName("."));
    TEST_CHECK(!noctalia::kwallet::isValidKwalletName(".."));
    TEST_CHECK(!noctalia::kwallet::isValidKwalletName("../foo"));
    TEST_CHECK(!noctalia::kwallet::isValidKwalletName("a/b"));
    TEST_CHECK(!noctalia::kwallet::isValidKwalletName("a\\b"));
    TEST_CHECK(!noctalia::kwallet::isValidKwalletName(std::string_view("a\0b", 3)));
    TEST_CHECK(!noctalia::kwallet::isValidKwalletName("bad\nname"));

    const TempDir dir("kwallet-cfg");
    TEST_CHECK(noctalia::kwallet::resolveDefaultKwalletName(dir.path()) == "kdewallet");

    writeTextFile(dir.path() / "kwalletrc", "[Wallet]\nDefault Wallet=work\n");
    TEST_CHECK(noctalia::kwallet::resolveDefaultKwalletName(dir.path()) == "work");

    writeTextFile(dir.path() / "kwalletrc", "[Wallet]\nDefault Wallet =  personal  \n");
    TEST_CHECK(noctalia::kwallet::resolveDefaultKwalletName(dir.path()) == "personal");

    writeTextFile(dir.path() / "kwalletrc", "[Wallet]\nDefault Wallet=../evil\n");
    TEST_CHECK(noctalia::kwallet::resolveDefaultKwalletName(dir.path()) == "kdewallet");

    writeTextFile(dir.path() / "kwalletrc", "[Wallet]\nDefault Wallet=foo/bar\n");
    TEST_CHECK(noctalia::kwallet::resolveDefaultKwalletName(dir.path()) == "kdewallet");

    writeTextFile(dir.path() / "kwalletrc", "[Wallet]\nDefault Wallet=\n");
    TEST_CHECK(noctalia::kwallet::resolveDefaultKwalletName(dir.path()) == "kdewallet");
  }

  void testReadKwalletSalt() {
    const TempDir dir("kwallet-salt");
    std::array<std::uint8_t, 56> expected{};
    for (std::size_t i = 0; i < expected.size(); ++i) {
      expected[i] = static_cast<std::uint8_t>(i + 10U);
    }
    const auto validPath = dir.path() / "kdewallet.salt";
    writeBinaryFile(validPath, expected.data(), expected.size());
    const auto loaded = noctalia::kwallet::readKwalletSalt(validPath);
    TEST_CHECK(loaded.has_value() && *loaded == expected);

    const auto shortPath = dir.path() / "short.salt";
    writeBinaryFile(shortPath, expected.data(), 55);
    TEST_CHECK(!noctalia::kwallet::readKwalletSalt(shortPath).has_value());

    std::array<std::uint8_t, 57> oversized{};
    const auto longPath = dir.path() / "long.salt";
    writeBinaryFile(longPath, oversized.data(), oversized.size());
    TEST_CHECK(!noctalia::kwallet::readKwalletSalt(longPath).has_value());

    const auto symlinkPath = dir.path() / "link.salt";
    std::filesystem::create_symlink(validPath, symlinkPath);
    TEST_CHECK(!noctalia::kwallet::readKwalletSalt(symlinkPath).has_value());

    const auto fifoPath = dir.path() / "fifo.salt";
    TEST_CHECK(::mkfifo(fifoPath.c_str(), 0600) == 0);
    TEST_CHECK(!noctalia::kwallet::readKwalletSalt(fifoPath).has_value());

    TEST_CHECK(!noctalia::kwallet::readKwalletSalt(dir.path() / "missing.salt").has_value());
  }

  void testFindKwalletDaemonBinaryPriority() {
    const TempDir root("kwallet-bins");
    const auto dir1 = root.path() / "dir1";
    const auto dir2 = root.path() / "dir2";
    std::filesystem::create_directories(dir1);
    std::filesystem::create_directories(dir2);

    createExecutableFile(dir1 / "kwalletd5");
    createExecutableFile(dir1 / "kwalletd6");
    createExecutableFile(dir2 / "ksecretd");

    // ksecretd in dir2 still beats kwalletd6/kwalletd5 in dir1.
    const auto found1 = noctalia::kwallet::findKwalletDaemonBinary({dir1, dir2});
    TEST_CHECK(found1.has_value() && *found1 == dir2 / "ksecretd");

    // Non-executable ksecretd is ignored, falling back to kwalletd6.
    TEST_CHECK(::chmod((dir2 / "ksecretd").c_str(), 0644) == 0);
    const auto found2 = noctalia::kwallet::findKwalletDaemonBinary({dir1, dir2});
    TEST_CHECK(found2.has_value() && *found2 == dir1 / "kwalletd6");

    std::filesystem::remove(dir1 / "kwalletd6");
    const auto found3 = noctalia::kwallet::findKwalletDaemonBinary({dir1, dir2});
    TEST_CHECK(found3.has_value() && *found3 == dir1 / "kwalletd5");

    std::filesystem::remove(dir1 / "kwalletd5");
    TEST_CHECK(!noctalia::kwallet::findKwalletDaemonBinary({dir1, dir2}).has_value());
  }

  void testBuildPamEnvironmentBlock() {
    const std::array<const char*, 12> env = {
        "DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/1000/bus",
        "WAYLAND_DISPLAY=wayland-1",
        "XDG_RUNTIME_DIR=/run/user/1000",
        "LC_ALL=en_US.UTF-8",
        "QT_QPA_PLATFORM=wayland",
        "AWS_SECRET_ACCESS_KEY=supersecret",
        "PAM_KWALLET5_LOGIN=/run/user/1000/kwallet5.socket",
        "MALFORMED_NO_EQUALS",
        "=EMPTY_KEY",
        "DISPLAY=bad\nINJECTED=1",
        "PATH=/usr/local/bin:/usr/bin",
        nullptr,
    };
    const std::string block = noctalia::kwallet::buildPamEnvironmentBlock(env.data());
    TEST_CHECK(block.contains("DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/1000/bus\n"));
    TEST_CHECK(block.contains("WAYLAND_DISPLAY=wayland-1\n"));
    TEST_CHECK(block.contains("XDG_RUNTIME_DIR=/run/user/1000\n"));
    TEST_CHECK(block.contains("LC_ALL=en_US.UTF-8\n"));
    TEST_CHECK(block.contains("QT_QPA_PLATFORM=wayland\n"));
    TEST_CHECK(block.contains("PATH=/usr/local/bin:/usr/bin\n"));
    TEST_CHECK(!block.contains("AWS_SECRET_ACCESS_KEY"));
    TEST_CHECK(!block.contains("PAM_KWALLET5_LOGIN"));
    TEST_CHECK(!block.contains("MALFORMED_NO_EQUALS"));
    TEST_CHECK(!block.contains("EMPTY_KEY"));
    TEST_CHECK(!block.contains("INJECTED=1"));
  }

  void testHandoffPamKwalletSocket() {
    const TempDir dir("kwallet-sock");
    const std::string socketPath = (dir.path() / "pam.sock").string();
    sockaddr_un addr{};
    TEST_CHECK(socketPath.size() < sizeof(addr.sun_path));

    const int listenFd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    TEST_CHECK(listenFd >= 0);
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, socketPath.data(), socketPath.size());
    TEST_CHECK(::bind(listenFd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0);
    TEST_CHECK(::listen(listenFd, 2) == 0);

    std::string received;
    std::thread server([listenFd, &received] {
      int clientFd = -1;
      do {
        clientFd = ::accept(listenFd, nullptr, nullptr);
      } while (clientFd < 0 && errno == EINTR);
      if (clientFd < 0) {
        return;
      }
      char buf[256];
      for (;;) {
        const ssize_t n = ::read(clientFd, buf, sizeof(buf));
        if (n > 0) {
          received.append(buf, static_cast<std::size_t>(n));
        } else if (n == 0 || errno != EINTR) {
          break;
        }
      }
      ::close(clientFd);
    });

    const std::string payload = "WAYLAND_DISPLAY=wayland-1\nXDG_RUNTIME_DIR=/run/user/1000\n";
    TEST_CHECK(noctalia::kwallet::handoffPamKwalletSocket(socketPath, payload));
    server.join();
    ::close(listenFd);
    TEST_CHECK(received == payload);

    TEST_CHECK(!noctalia::kwallet::handoffPamKwalletSocket((dir.path() / "missing.sock").string(), payload));
  }

  void testUnlockKwalletWithMockDaemon(const std::filesystem::path& selfExe) {
    const TempDir root("kwallet-unlock");
    const auto cfgHome = root.path() / "config";
    const auto dataHome = root.path() / "data";
    const auto runtimeDir = root.path() / "runtime";
    const auto outDir = root.path() / "out";
    std::filesystem::create_directories(cfgHome);
    std::filesystem::create_directories(dataHome / "kwalletd");
    std::filesystem::create_directories(runtimeDir);
    std::filesystem::create_directories(outDir);

    writeTextFile(cfgHome / "kwalletrc", "[Wallet]\nDefault Wallet=work\n");
    std::array<std::uint8_t, noctalia::kwallet::kKwalletKeySize> salt{};
    for (std::size_t i = 0; i < salt.size(); ++i) {
      salt[i] = static_cast<std::uint8_t>(i);
    }
    writeBinaryFile(dataHome / "kwalletd" / "work.salt", salt.data(), salt.size());

    const auto expectedHash = noctalia::kwallet::deriveKwalletPbkdf2Sha512("correct horse battery staple", salt);
    const std::string expectedEnv = "WAYLAND_DISPLAY=wayland-1\nDBUS_SESSION_BUS_ADDRESS=unix:path=/tmp/bus\n";

    ::setenv("NOCTALIA_KWALLET_MOCK_OUT_DIR", outDir.c_str(), 1);
    ::setenv("NOCTALIA_KWALLET_MOCK_MODE", "ok", 1);
    ::unsetenv("PAM_KWALLET5_LOGIN");

    noctalia::kwallet::KwalletUnlockOptions opts;
    opts.daemonPath = selfExe;
    opts.xdgConfigHome = cfgHome;
    opts.xdgDataHome = dataHome;
    opts.runtimeDir = runtimeDir;
    opts.envBlock = expectedEnv;
    opts.dbusPollTimeout = std::chrono::milliseconds(2000);
    opts.dbusPollInterval = std::chrono::milliseconds(10);
    opts.queryState = [&outDir] {
      std::error_code ec;
      return std::filesystem::exists(outDir / "ready", ec) ? noctalia::kwallet::KwalletState::Unlocked
                                                           : noctalia::kwallet::KwalletState::Locked;
    };

    TEST_CHECK(noctalia::kwallet::unlockKwalletWithPassword("correct horse battery staple", opts));
    TEST_CHECK(std::getenv("PAM_KWALLET5_LOGIN") == nullptr);
    const std::string recordedPamSocket = readTextFile(outDir / "pam_socket.txt");
    TEST_CHECK(recordedPamSocket.starts_with((runtimeDir / "noctalia-kwallet" / "pam-").string()));
    TEST_CHECK(recordedPamSocket.ends_with(".sock"));
    TEST_CHECK(readTextFile(outDir / "argv.txt") == "--pam-login\n3\n4\n");
    const auto receivedHash = readBinaryFile(outDir / "hash.bin");
    TEST_CHECK(receivedHash.size() == expectedHash.size());
    TEST_CHECK(std::ranges::equal(receivedHash, expectedHash));
    TEST_CHECK(readTextFile(outDir / "env.txt") == expectedEnv);

    const auto socketDir = runtimeDir / "noctalia-kwallet";
    TEST_CHECK(std::filesystem::is_directory(socketDir));
    TEST_CHECK(std::filesystem::is_empty(socketDir));

    // Early-exit failure path must not crash with SIGPIPE and must still clean up temp socket.
    std::filesystem::remove(outDir / "ready");
    ::setenv("NOCTALIA_KWALLET_MOCK_MODE", "early-exit", 1);
    opts.dbusPollTimeout = std::chrono::milliseconds(100);
    TEST_CHECK(!noctalia::kwallet::unlockKwalletWithPassword("correct horse battery staple", opts));
    TEST_CHECK(std::filesystem::is_empty(socketDir));

    // Already-unlocked short-circuit succeeds without touching missing salt.
    noctalia::kwallet::KwalletUnlockOptions alreadyOpen;
    alreadyOpen.saltPath = root.path() / "does-not-exist.salt";
    alreadyOpen.queryState = [] { return noctalia::kwallet::KwalletState::Unlocked; };
    TEST_CHECK(noctalia::kwallet::unlockKwalletWithPassword("anything", alreadyOpen));

    ::unsetenv("NOCTALIA_KWALLET_MOCK_OUT_DIR");
    ::unsetenv("NOCTALIA_KWALLET_MOCK_MODE");
  }

} // namespace

int main(int argc, char* argv[]) {
  if (argc >= 2 && std::string_view(argv[1]) == "--pam-login") {
    return runMockPamLoginDaemon(argc, argv);
  }

  testPbkdf2Sha512Vector();
  testResolveDefaultWalletName();
  testReadKwalletSalt();
  testFindKwalletDaemonBinaryPriority();
  testBuildPamEnvironmentBlock();
  testHandoffPamKwalletSocket();
  testUnlockKwalletWithMockDaemon(selfExecutablePath(argv[0]));
  return 0;
}
