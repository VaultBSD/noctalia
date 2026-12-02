#include "platform/freebsd/freebsd_session_power.h"

#include "core/log.h"

#include <sdbus-c++/sdbus-c++.h>
#include <span>
#include <utility>

namespace noctalia::platform::freebsd {

  namespace {

    constexpr Logger kLog("session");
    constexpr std::chrono::milliseconds kSyncPowerTimeout{5000};

    constexpr auto kConsoleKitBusName = "org.freedesktop.ConsoleKit";
    constexpr auto kConsoleKitManagerPath = "/org/freedesktop/ConsoleKit/Manager";
    constexpr auto kConsoleKitManagerInterface = "org.freedesktop.ConsoleKit.Manager";
    constexpr auto kUnknownMethodError = "org.freedesktop.DBus.Error.UnknownMethod";

    std::string_view actionLabel(PowerAction action) noexcept {
      switch (action) {
      case PowerAction::Suspend:
        return "suspend";
      case PowerAction::Reboot:
        return "reboot";
      case PowerAction::Shutdown:
        return "shutdown";
      }
      return "unknown";
    }

    std::string commandLabel(const std::vector<std::string>& args) {
      std::string label;
      for (const std::string& arg : args) {
        if (arg.empty()) {
          continue;
        }
        if (!label.empty()) {
          label += ' ';
        }
        label += arg;
      }
      return label.empty() ? "<empty>" : label;
    }

    void logCommandFailure(
        std::string_view action, std::string_view label, const process::RunResult& result,
        std::optional<std::chrono::milliseconds> timeout
    ) {
      if (result.timedOut) {
        kLog.warn(
            "{}: {} timed out after {}ms", action, label, timeout.value_or(std::chrono::milliseconds::zero()).count()
        );
        return;
      }
      if (!result.err.empty()) {
        kLog.warn("{}: {} failed with code {}: {}", action, label, result.exitCode, result.err);
        return;
      }
      if (!result.out.empty()) {
        kLog.warn("{}: {} failed with code {}: {}", action, label, result.exitCode, result.out);
        return;
      }
      kLog.warn("{}: {} failed with code {}", action, label, result.exitCode);
    }

    void invokeConsoleKitMethod(sdbus::IProxy& proxy, const char* method, const char* legacyMethod) {
      try {
        proxy.callMethod(method).onInterface(kConsoleKitManagerInterface).withArguments(true);
      } catch (const sdbus::Error& error) {
        if (legacyMethod == nullptr || error.getName() != sdbus::Error::Name{kUnknownMethodError}) {
          throw;
        }
        proxy.callMethod(legacyMethod).onInterface(kConsoleKitManagerInterface);
      }
    }

    bool tryConsoleKitPowerAction(PowerAction action) {
      const std::string_view label = actionLabel(action);
      try {
        auto connection = sdbus::createSystemBusConnection();
        auto proxy = sdbus::createProxy(
            *connection, sdbus::ServiceName{kConsoleKitBusName}, sdbus::ObjectPath{kConsoleKitManagerPath}
        );
        switch (action) {
        case PowerAction::Suspend:
          invokeConsoleKitMethod(*proxy, "Suspend", nullptr);
          break;
        case PowerAction::Reboot:
          invokeConsoleKitMethod(*proxy, "Reboot", "Restart");
          break;
        case PowerAction::Shutdown:
          invokeConsoleKitMethod(*proxy, "PowerOff", "Stop");
          break;
        }
        kLog.info("{}: ConsoleKit2 request accepted", label);
        return true;
      } catch (const sdbus::Error& error) {
        kLog.warn("{}: ConsoleKit2 request failed: {}", label, error.what());
        return false;
      }
    }

    std::span<const std::vector<std::string>> syncFallbackCommands(PowerAction action) {
      static const std::vector<std::vector<std::string>> kRebootCommands = {
          {"/sbin/shutdown", "-r", "now"},
          {"sudo", "-n", "/sbin/shutdown", "-r", "now"},
          {"doas", "-n", "/sbin/shutdown", "-r", "now"},
      };
      static const std::vector<std::vector<std::string>> kShutdownCommands = {
          {"/sbin/shutdown", "-p", "now"},
          {"sudo", "-n", "/sbin/shutdown", "-p", "now"},
          {"doas", "-n", "/sbin/shutdown", "-p", "now"},
      };
      static const std::vector<std::vector<std::string>> kSuspendCommands = {
          {"/usr/sbin/zzz"},
          {"/usr/sbin/acpiconf", "-s", "3"},
          {"sudo", "-n", "/usr/sbin/acpiconf", "-s", "3"},
          {"sudo", "-n", "/usr/sbin/zzz"},
          {"doas", "-n", "/usr/sbin/acpiconf", "-s", "3"},
          {"doas", "-n", "/usr/sbin/zzz"},
      };

      switch (action) {
      case PowerAction::Reboot:
        return kRebootCommands;
      case PowerAction::Shutdown:
        return kShutdownCommands;
      case PowerAction::Suspend:
        return kSuspendCommands;
      }
      return {};
    }

    std::span<const std::vector<std::string>> detachedFallbackCommands(PowerAction action) {
      static const std::vector<std::vector<std::string>> kRebootCommands = {
          {"pkexec", "/sbin/shutdown", "-r", "now"},
      };
      static const std::vector<std::vector<std::string>> kShutdownCommands = {
          {"pkexec", "/sbin/shutdown", "-p", "now"},
      };
      static const std::vector<std::vector<std::string>> kSuspendCommands = {
          {"pkexec", "/usr/sbin/acpiconf", "-s", "3"},
      };

      switch (action) {
      case PowerAction::Reboot:
        return kRebootCommands;
      case PowerAction::Shutdown:
        return kShutdownCommands;
      case PowerAction::Suspend:
        return kSuspendCommands;
      }
      return {};
    }

  } // namespace

  std::optional<PowerAction> powerActionFromName(std::string_view action) noexcept {
    if (action == "suspend") {
      return PowerAction::Suspend;
    }
    if (action == "reboot") {
      return PowerAction::Reboot;
    }
    if (action == "shutdown") {
      return PowerAction::Shutdown;
    }
    return std::nullopt;
  }

  PowerActionOps defaultPowerActionOps() {
    return PowerActionOps{
        .tryConsoleKit = tryConsoleKitPowerAction,
        .commandExists = process::commandExists,
        .runSync =
            [](const std::vector<std::string>& args, std::optional<std::chrono::milliseconds> timeout) {
              return timeout.has_value() ? process::runSyncWithTimeout(args, *timeout) : process::runSync(args);
            },
        .runDetached = [](const std::vector<std::string>& args) { return process::runAsync(args); },
    };
  }

  bool executePowerAction(PowerAction action, const PowerActionOps& ops) {
    const std::string_view actionName = actionLabel(action);

    if (ops.tryConsoleKit && ops.tryConsoleKit(action)) {
      return true;
    }

    const std::optional<std::chrono::milliseconds> syncTimeout =
        action == PowerAction::Suspend ? std::nullopt : std::optional<std::chrono::milliseconds>{kSyncPowerTimeout};

    bool attempted = false;
    if (ops.runSync) {
      for (const auto& cmd : syncFallbackCommands(action)) {
        if (cmd.empty() || cmd.front().empty()) {
          continue;
        }
        // Only probe the leading executable (e.g. sudo/doas); /sbin/shutdown is 04550 root:operator.
        if (ops.commandExists && !ops.commandExists(cmd.front().c_str())) {
          kLog.debug("{}: {} not found", actionName, cmd.front());
          continue;
        }
        attempted = true;
        const std::string label = commandLabel(cmd);
        const process::RunResult result = ops.runSync(cmd, syncTimeout);
        if (result) {
          kLog.info("{}: {} accepted", actionName, label);
          return true;
        }
        logCommandFailure(actionName, label, result, syncTimeout);
      }
    }

    if (ops.runDetached) {
      bool notifiedAuth = false;
      for (const auto& cmd : detachedFallbackCommands(action)) {
        if (cmd.empty() || cmd.front().empty()) {
          continue;
        }
        if (ops.commandExists && !ops.commandExists(cmd.front().c_str())) {
          kLog.debug("{}: {} not found", actionName, cmd.front());
          continue;
        }
        if (!notifiedAuth && ops.beforeInteractiveAuth) {
          ops.beforeInteractiveAuth();
          notifiedAuth = true;
        }
        attempted = true;
        const std::string label = commandLabel(cmd);
        if (ops.runDetached(cmd)) {
          kLog.info("{}: {} launched", actionName, label);
          return true;
        }
        kLog.warn("{}: {} failed to launch", actionName, label);
      }
    }

    if (!attempted) {
      kLog.warn("{}: no supported command found", actionName);
    } else {
      kLog.warn("{}: all command methods failed", actionName);
    }
    return false;
  }

} // namespace noctalia::platform::freebsd
