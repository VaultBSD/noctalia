#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace noctalia::kwallet {

  inline constexpr std::size_t kKwalletKeySize = 56;
  inline constexpr std::uint32_t kKwalletPbkdf2Iterations = 50000;

  enum class KwalletState : std::uint8_t {
    Unlocked,
    Locked,
    NotRunning,
    Unknown,
  };

  struct KwalletUnlockOptions {
    std::optional<std::filesystem::path> daemonPath;
    std::optional<std::filesystem::path> saltPath;
    std::optional<std::filesystem::path> xdgConfigHome;
    std::optional<std::filesystem::path> xdgDataHome;
    std::optional<std::filesystem::path> runtimeDir;
    std::optional<std::string> envBlock;
    std::function<KwalletState()> queryState;
    std::chrono::milliseconds dbusPollTimeout{2000};
    std::chrono::milliseconds dbusPollInterval{50};
  };

  /// Derives a 56-byte Blowfish key using RFC 2898 PBKDF2-HMAC-SHA512 (50,000 iterations),
  /// matching KDE kwallet-pam.
  std::array<std::uint8_t, kKwalletKeySize>
  deriveKwalletPbkdf2Sha512(std::string_view password, const std::array<std::uint8_t, kKwalletKeySize>& salt);

  /// Returns true if name is a safe single-component KWallet name.
  bool isValidKwalletName(std::string_view name) noexcept;

  /// Resolves [Wallet] Default Wallet from <xdgConfigHome>/kwalletrc; defaults to "kdewallet".
  std::string resolveDefaultKwalletName(const std::filesystem::path& xdgConfigHome);

  /// Reads an exact 56-byte KWallet Blowfish salt file without following symlinks.
  std::optional<std::array<std::uint8_t, kKwalletKeySize>> readKwalletSalt(const std::filesystem::path& saltPath);

  /// Searches searchDirs (or PATH + /usr/local/bin + /usr/bin) for ksecretd > kwalletd6 > kwalletd5.
  std::optional<std::filesystem::path>
  findKwalletDaemonBinary(const std::vector<std::filesystem::path>& searchDirs = {});

  /// Formats allowlisted safe session environment variables as KEY=VALUE\n lines.
  std::string buildPamEnvironmentBlock(const char* const* envp);

  /// Sends envBlock over a Unix domain stream socket (e.g. PAM_KWALLET5_LOGIN).
  bool handoffPamKwalletSocket(std::string_view socketPath, std::string_view envBlock);

  /// Queries KWallet / Secret Service lock state using a private short-lived D-Bus session connection.
  KwalletState queryKwalletLockState(std::string_view walletName = {});

  /// Starts KWallet for the session (forwards PAM_KWALLET5_LOGIN env if present, else starts daemon if needed).
  bool startKwalletSession();

  /// Locks open KWallet / Secret Service default collections on a private short-lived D-Bus connection.
  bool lockKwalletOnSessionBus();

  /// Unlocks an existing Blowfish KWallet using password via the --pam-login pipe + env socket handoff.
  bool unlockKwalletWithPassword(std::string_view password, const KwalletUnlockOptions& opts = {});

} // namespace noctalia::kwallet
