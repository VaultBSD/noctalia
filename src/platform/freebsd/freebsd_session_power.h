#pragma once

#include "system/process.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace noctalia::platform::freebsd {

  enum class PowerAction : std::uint8_t {
    Suspend,
    Reboot,
    Shutdown,
  };

  /// Dependency-injected hooks for FreeBSD session power execution and testing.
  struct PowerActionOps {
    std::function<bool(PowerAction)> tryConsoleKit;
    std::function<bool(const char*)> commandExists;
    std::function<process::RunResult(const std::vector<std::string>&, std::optional<std::chrono::milliseconds>)>
        runSync;
    std::function<bool(const std::vector<std::string>&)> runDetached;
    /// Invoked right before launching interactive pkexec fallback so any input-blocking
    /// overlay can dismiss and let the Polkit authentication dialog receive input.
    std::function<void()> beforeInteractiveAuth;
    /// Returns true when kernel S0ix sleep (`dev.asus_s0ix`) is enabled in active `s2idle` mode.
    std::function<bool()> isS0ixSuspendReady;
  };

  /// Maps a session action name ("suspend", "reboot", "shutdown") to PowerAction.
  [[nodiscard]] std::optional<PowerAction> powerActionFromName(std::string_view action) noexcept;

  /// Returns the default production FreeBSD power action hooks (ConsoleKit2 + process helpers).
  [[nodiscard]] PowerActionOps defaultPowerActionOps();

  /// Executes Suspend, Reboot, or Shutdown via ConsoleKit2, synchronous fallbacks, or pkexec.
  [[nodiscard]] bool executePowerAction(PowerAction action, const PowerActionOps& ops = defaultPowerActionOps());

} // namespace noctalia::platform::freebsd
