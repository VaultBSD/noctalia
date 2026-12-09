#include "shell/session/session_action_runner.h"

#include "compositors/compositor_detect.h"
#include "compositors/compositor_platform.h"
#include "core/log.h"
#include "core/platform_backends.h"
#include "i18n/i18n.h"
#include "notification/notifications.h"
#include "shell/lockscreen/lock_screen.h"
#ifdef __FreeBSD__
#include "platform/freebsd/freebsd_session_power.h"
#endif
#include "system/process.h"
#include "util/string_utils.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace {

  constexpr Logger kLog("session");
  constexpr std::chrono::milliseconds kPowerCommandTimeout{5000};

  enum class PowerLaunchMode {
    Blocking,
    Detached,
  };

  const char* valueOrUnset(const char* value) { return value != nullptr && value[0] != '\0' ? value : "<unset>"; }

  void logActionContext(std::string_view action) {
    const compositors::CompositorKind compositor = compositors::detect();
    kLog.info(
        "{} requested: compositor={} env_hint=\"{}\" xdg_session_id={} user={}", action, compositors::name(compositor),
        compositors::envHint(), valueOrUnset(std::getenv("XDG_SESSION_ID")), valueOrUnset(std::getenv("USER"))
    );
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

  void
  logSessionCommandFailure(std::string_view action, std::string_view commandLabel, const process::RunResult& result) {
    if (result.timedOut) {
      kLog.warn("{}: {} timed out after {}ms", action, commandLabel, kPowerCommandTimeout.count());
    } else if (!result.err.empty()) {
      kLog.warn("{}: {} failed with code {}: {}", action, commandLabel, result.exitCode, result.err);
    } else if (!result.out.empty()) {
      kLog.warn("{}: {} failed with code {}: {}", action, commandLabel, result.exitCode, result.out);
    } else {
      kLog.warn("{}: {} failed with code {}", action, commandLabel, result.exitCode);
    }
  }

  const std::vector<std::vector<std::string>>& suspendCommandVariants() {
    static const std::vector<std::vector<std::string>> variants = {
        {"systemctl", "suspend"},
        {"loginctl", "suspend"},
        {"pm-suspend"},
        {"zzz"},
        {"pkexec", "pm-suspend"},
        {"run0", "pm-suspend"},
        {"pkexec", "sh", "-c", "echo mem > /sys/power/state"},
        {"run0", "sh", "-c", "echo mem > /sys/power/state"},
        {"sudo", "-n", "pm-suspend"},
        {"sudo", "-n", "zzz"},
        {"sudo", "-n", "sh", "-c", "echo mem > /sys/power/state"},
    };
    return variants;
  }

  const std::vector<std::vector<std::string>>& rebootCommandVariants() {
    static const std::vector<std::vector<std::string>> variants = {
        {"systemctl", "reboot"}, {"loginctl", "reboot"}, {"reboot"},         {"/sbin/reboot"},
        {"/usr/sbin/reboot"},    {"pkexec", "reboot"},   {"run0", "reboot"}, {"sudo", "-n", "reboot"},
    };
    return variants;
  }

  const std::vector<std::vector<std::string>>& rebootUefiCommandVariants() {
    static const std::vector<std::vector<std::string>> variants = {
        {"systemctl", "reboot", "--firmware-setup"},
    };
    return variants;
  }

  const std::vector<std::vector<std::string>>& shutdownCommandVariants() {
    static const std::vector<std::vector<std::string>> variants = {
        {"systemctl", "poweroff"}, {"loginctl", "poweroff"}, {"poweroff"},         {"/sbin/poweroff"},
        {"/usr/sbin/poweroff"},    {"pkexec", "poweroff"},   {"run0", "poweroff"}, {"sudo", "-n", "poweroff"},
    };
    return variants;
  }

  [[nodiscard]] bool runResolvedPowerCommand(
      std::string_view action, const std::vector<std::vector<std::string>>& commands,
      std::optional<std::size_t>& cacheIdx, PowerLaunchMode mode
  ) {
    if (commands.empty()) {
      kLog.warn("{}: no supported command found", action);
      cacheIdx.reset();
      return false;
    }

    bool attempted = false;
    const std::size_t start = cacheIdx.value_or(0) % commands.size();
    for (std::size_t offset = 0; offset < commands.size(); ++offset) {
      const std::size_t idx = (start + offset) % commands.size();
      const auto& command = commands[idx];
      if (command.empty() || command.front().empty()) {
        continue;
      }

      const char* executable = command.front().c_str();
      if (!process::commandExists(executable)) {
        kLog.debug("{}: {} not found", action, executable);
        continue;
      }

      attempted = true;
      const std::string label = commandLabel(command);
      if (mode == PowerLaunchMode::Detached) {
        if (process::runAsync(command)) {
          kLog.info("{}: {} launched", action, label);
          cacheIdx = idx;
          return true;
        }
        kLog.warn("{}: {} failed to launch", action, label);
        continue;
      }

      const process::RunResult result = process::runSyncWithTimeout(command, kPowerCommandTimeout);
      if (result) {
        kLog.info("{}: {} accepted", action, label);
        cacheIdx = idx;
        return true;
      }
      logSessionCommandFailure(action, label, result);
    }

    if (!attempted) {
      kLog.warn("{}: no supported command found", action);
    } else {
      kLog.warn("{}: all command methods failed", action);
    }
    cacheIdx.reset();
    return false;
  }

  [[nodiscard]] bool runPowerOverride(std::string_view action, const std::string& command, PowerLaunchMode mode) {
    if (mode == PowerLaunchMode::Detached) {
      if (process::runAsync(command)) {
        kLog.info("{}: custom override launched", action);
        return true;
      }
      kLog.warn("{}: custom override failed to launch", action);
      return false;
    }

    const process::RunResult result = process::runSync(command);
    if (result) {
      kLog.info("{}: custom override accepted", action);
      return true;
    }
    logSessionCommandFailure(action, command, result);
    return false;
  }

  [[nodiscard]] bool runPowerActionResolved(
      std::string_view action, const std::optional<std::string>& commandOverride,
      const std::vector<std::vector<std::string>>& variants, std::optional<std::size_t>& cacheIdx, PowerLaunchMode mode
#ifdef __FreeBSD__
      ,
      std::function<void()> beforeInteractiveAuth = {}
#endif
  ) {
    if (commandOverride.has_value()) {
      return runPowerOverride(action, *commandOverride, mode);
    }
#ifdef __FreeBSD__
    if (const auto freebsdAction = noctalia::platform::freebsd::powerActionFromName(action);
        freebsdAction.has_value()) {
      auto ops = noctalia::platform::freebsd::defaultPowerActionOps();
      ops.beforeInteractiveAuth = std::move(beforeInteractiveAuth);
      return noctalia::platform::freebsd::executePowerAction(*freebsdAction, ops);
    }
#endif
    return runResolvedPowerCommand(action, variants, cacheIdx, mode);
  }

  // `systemctl reboot --firmware-setup` needs systemd and a UEFI boot.
  bool rebootUefiSupported() {
    if constexpr (!noctalia::platform::kHasLogind) {
      return false;
    }
    std::error_code ec;
    return std::filesystem::is_directory("/sys/firmware/efi", ec) && process::commandExists("systemctl");
  }

  [[nodiscard]] bool requestLock(LockScreen& lockScreen) {
    logActionContext("lock");
    if (!lockScreen.lock()) {
      kLog.warn("lock: lock screen request failed");
      return false;
    }
    kLog.info("lock: lock screen requested");
    return true;
  }

  void runPowerAction(std::function<bool()> hook, std::function<bool()> action, std::string_view actionName) {
    std::thread([hook = std::move(hook), action = std::move(action), actionName = std::string(actionName)] mutable {
      // A failing hook (e.g. killing an app that isn't running) must not block the action.
      if (hook && !hook()) {
        kLog.warn("{}: a configured hook failed, continuing", actionName);
      }
      if (!action()) {
        kLog.warn("{} failed after hooks completed", actionName);
      }
    }).detach();
  }

  void runShellCommand(std::function<bool()> hook, std::string command, std::string_view actionName) {
    std::thread([hook = std::move(hook), command = std::move(command), actionName = std::string(actionName)] mutable {
      if (hook && !hook()) {
        kLog.warn("{}: a configured hook failed, continuing", actionName);
      }
      if (!process::runAsync(command)) {
        kLog.warn("{}: command failed", actionName);
      }
    }).detach();
  }

} // namespace

struct SessionActionRunner::PowerState {
  explicit PowerState(SessionActionHooks initialHooks) : hooks(std::move(initialHooks)) {}

  std::mutex mutex;
  std::mutex lifecycleMutex;
  bool alive = true;
  SessionActionHooks hooks;

  std::uint64_t configGeneration = 0;
  std::optional<std::string> suspendCommandOverride;
  std::optional<std::string> rebootCommandOverride;
  std::optional<std::string> shutdownCommandOverride;

  // Auto-detection cache: where to start scanning fallback variants next time.
  std::optional<std::size_t> cachedSuspendAutoStartIdx;
  std::optional<std::size_t> cachedRebootAutoStartIdx;
  std::optional<std::size_t> cachedRebootUefiAutoStartIdx;
  std::optional<std::size_t> cachedShutdownAutoStartIdx;
};

namespace {

  enum class PowerActionKind {
    Suspend,
    Reboot,
    RebootUefi,
    Shutdown,
  };

  bool
  executePowerActionWithState(const std::shared_ptr<SessionActionRunner::PowerState>& state, PowerActionKind kind) {
    if (!state) {
      return false;
    }

    std::string_view actionName;
    const std::vector<std::vector<std::string>>* variants = nullptr;
    switch (kind) {
    case PowerActionKind::Suspend:
      actionName = "suspend";
      variants = &suspendCommandVariants();
      break;
    case PowerActionKind::Reboot:
      actionName = "reboot";
      variants = &rebootCommandVariants();
      break;
    case PowerActionKind::RebootUefi:
      actionName = "reboot_uefi";
      variants = &rebootUefiCommandVariants();
      break;
    case PowerActionKind::Shutdown:
      actionName = "shutdown";
      variants = &shutdownCommandVariants();
      break;
    }

    logActionContext(actionName);

    std::optional<std::string> commandOverride;
    std::optional<std::size_t> cachedIdx;
    std::uint64_t snapshotGen = 0;
    std::function<void()> onBeforePlainSuspend;
    std::function<void()> onPlainSuspendAborted;
#ifdef __FreeBSD__
    std::function<void(std::string_view)> onPowerTransitionStarted;
    std::function<void()> onPowerTransitionFailed;
    std::function<void()> onSuspendResumed;
#endif
    {
      std::scoped_lock lock(state->mutex);
      snapshotGen = state->configGeneration;
      switch (kind) {
      case PowerActionKind::Suspend:
        commandOverride = state->suspendCommandOverride;
        cachedIdx = state->cachedSuspendAutoStartIdx;
        onBeforePlainSuspend = state->hooks.onBeforePlainSuspend;
        onPlainSuspendAborted = state->hooks.onPlainSuspendAborted;
#ifdef __FreeBSD__
        onSuspendResumed = state->hooks.onSuspendResumed;
#endif
        break;
      case PowerActionKind::Reboot:
        commandOverride = state->rebootCommandOverride;
        cachedIdx = state->cachedRebootAutoStartIdx;
#ifdef __FreeBSD__
        onPowerTransitionStarted = state->hooks.onPowerTransitionStarted;
        onPowerTransitionFailed = state->hooks.onPowerTransitionFailed;
#endif
        break;
      case PowerActionKind::RebootUefi:
        cachedIdx = state->cachedRebootUefiAutoStartIdx;
        break;
      case PowerActionKind::Shutdown:
        commandOverride = state->shutdownCommandOverride;
        cachedIdx = state->cachedShutdownAutoStartIdx;
#ifdef __FreeBSD__
        onPowerTransitionStarted = state->hooks.onPowerTransitionStarted;
        onPowerTransitionFailed = state->hooks.onPowerTransitionFailed;
#endif
        break;
      }
    }

    if (kind == PowerActionKind::Suspend && onBeforePlainSuspend) {
      onBeforePlainSuspend();
    }

#ifdef __FreeBSD__
    const bool trackTransition =
        !commandOverride.has_value() && (kind == PowerActionKind::Reboot || kind == PowerActionKind::Shutdown);
    if (trackTransition && onPowerTransitionStarted) {
      onPowerTransitionStarted(actionName);
    }

    const bool started = runPowerActionResolved(
        actionName, commandOverride, *variants, cachedIdx, PowerLaunchMode::Detached,
        trackTransition ? onPowerTransitionFailed : std::function<void()>{}
    );

    if (trackTransition && !started && onPowerTransitionFailed) {
      onPowerTransitionFailed();
    }
#else
    const bool started =
        runPowerActionResolved(actionName, commandOverride, *variants, cachedIdx, PowerLaunchMode::Detached);
#endif

    if (kind == PowerActionKind::Suspend && !started && onPlainSuspendAborted) {
      onPlainSuspendAborted();
    }
#ifdef __FreeBSD__
    if (kind == PowerActionKind::Suspend && started && onSuspendResumed) {
      onSuspendResumed();
    }
#endif

    if (!commandOverride.has_value()) {
      std::scoped_lock lock(state->mutex);
      if (state->configGeneration == snapshotGen) {
        switch (kind) {
        case PowerActionKind::Suspend:
          state->cachedSuspendAutoStartIdx = cachedIdx;
          break;
        case PowerActionKind::Reboot:
          state->cachedRebootAutoStartIdx = cachedIdx;
          break;
        case PowerActionKind::RebootUefi:
          state->cachedRebootUefiAutoStartIdx = cachedIdx;
          break;
        case PowerActionKind::Shutdown:
          state->cachedShutdownAutoStartIdx = cachedIdx;
          break;
        }
      }
    }

    return started;
  }

} // namespace

SessionActionRunner::SessionActionRunner(CompositorPlatform& platform, LockScreen& lockScreen, SessionActionHooks hooks)
    : m_platform(platform), m_lockScreen(lockScreen), m_powerState(std::make_shared<PowerState>(std::move(hooks))) {}

SessionActionRunner::~SessionActionRunner() {
  if (m_powerState) {
    std::scoped_lock lock(m_powerState->lifecycleMutex);
    m_powerState->alive = false;
  }
}

void SessionActionRunner::setHooks(SessionActionHooks hooks) {
  std::scoped_lock lock(m_powerState->mutex);
  m_powerState->hooks = std::move(hooks);
}

void SessionActionRunner::setPowerConfig(const ShellSessionConfig::ShellSessionPowerConfig& power) {
  std::scoped_lock lock(m_powerState->mutex);
  ++m_powerState->configGeneration;
  m_powerState->suspendCommandOverride = power.suspend;
  m_powerState->rebootCommandOverride = power.reboot;
  m_powerState->shutdownCommandOverride = power.shutdown;
  m_powerState->cachedSuspendAutoStartIdx.reset();
  m_powerState->cachedRebootAutoStartIdx.reset();
  m_powerState->cachedRebootUefiAutoStartIdx.reset();
  m_powerState->cachedShutdownAutoStartIdx.reset();
}

void SessionActionRunner::invoke(const SessionPanelActionConfig& cfg) const {
  if (cfg.command.has_value() && !StringUtils::trim(*cfg.command).empty()) {
    runShellCommand(hookFor(cfg.action), StringUtils::trim(*cfg.command), cfg.action);
    return;
  }

  if (cfg.action == "command") {
    kLog.warn("session panel: custom action missing command");
    return;
  }

  SessionActionHooks hooksCopy;
  {
    std::scoped_lock lock(m_powerState->mutex);
    hooksCopy = m_powerState->hooks;
  }

  if (cfg.action == "logout") {
    runPowerAction(
        hooksCopy.onLogout,
        [state = m_powerState, platform = &m_platform] {
          std::scoped_lock lock(state->lifecycleMutex);
          return state->alive && platform->requestSessionExit();
        },
        "logout"
    );
    return;
  }
  if (cfg.action == "suspend") {
    runPowerAction(
        {}, [state = m_powerState] { return executePowerActionWithState(state, PowerActionKind::Suspend); }, "suspend"
    );
    return;
  }
  if (cfg.action == "lock_and_suspend") {
    if (!lockThenSuspendDetached()) {
      notify::error("Noctalia", i18n::tr("session.errors.lock-title"), i18n::tr("session.errors.lock-body"));
    }
    return;
  }
  if (cfg.action == "reboot") {
    auto proceed = [state = m_powerState, hook = std::move(hooksCopy.onReboot)] mutable {
      runPowerAction(hook, [state] { return executePowerActionWithState(state, PowerActionKind::Reboot); }, "reboot");
    };
#ifdef __FreeBSD__
    if (hooksCopy.onPowerConfirmRequested && hooksCopy.onPowerConfirmRequested(cfg.action, proceed)) {
      return;
    }
#endif
    proceed();
    return;
  }
  if (cfg.action == "reboot_uefi") {
    // Check before the rebooting hook runs so an unsupported system doesn't fire it for nothing.
    if (!rebootUefiSupported()) {
      kLog.error("reboot_uefi: requires systemd and a UEFI boot");
      return;
    }
    runPowerAction(
        hooksCopy.onReboot,
        [state = m_powerState] { return executePowerActionWithState(state, PowerActionKind::RebootUefi); },
        "reboot_uefi"
    );
    return;
  }
  if (cfg.action == "shutdown") {
    auto proceed = [state = m_powerState, hook = std::move(hooksCopy.onShutdown)] mutable {
      runPowerAction(
          hook, [state] { return executePowerActionWithState(state, PowerActionKind::Shutdown); }, "shutdown"
      );
    };
#ifdef __FreeBSD__
    if (hooksCopy.onPowerConfirmRequested && hooksCopy.onPowerConfirmRequested(cfg.action, proceed)) {
      return;
    }
#endif
    proceed();
    return;
  }
  if (cfg.action == "lock") {
    if (!lock()) {
      notify::error("Noctalia", i18n::tr("session.errors.lock-title"), i18n::tr("session.errors.lock-body"));
    }
    return;
  }
}

std::function<bool()> SessionActionRunner::hookFor(std::string_view action) const {
  std::scoped_lock lock(m_powerState->mutex);
  if (action == "logout") {
    return m_powerState->hooks.onLogout;
  }
  if (action == "reboot" || action == "reboot_uefi") {
    return m_powerState->hooks.onReboot;
  }
  if (action == "shutdown") {
    return m_powerState->hooks.onShutdown;
  }
  return {};
}

bool SessionActionRunner::lock() const { return requestLock(m_lockScreen); }

bool SessionActionRunner::requestSuspendDetached() const {
#ifdef __FreeBSD__
  std::thread([state = m_powerState] { (void)executePowerActionWithState(state, PowerActionKind::Suspend); }).detach();
  return true;
#else
  return executePowerActionWithState(m_powerState, PowerActionKind::Suspend);
#endif
}

bool SessionActionRunner::requestRebootDetached() const {
  return executePowerActionWithState(m_powerState, PowerActionKind::Reboot);
}

bool SessionActionRunner::requestRebootUefiDetached() const {
  return executePowerActionWithState(m_powerState, PowerActionKind::RebootUefi);
}

bool SessionActionRunner::requestShutdownDetached() const {
  return executePowerActionWithState(m_powerState, PowerActionKind::Shutdown);
}

bool SessionActionRunner::lockThenSuspendDetached() const {
  m_lockScreen.runAfterSessionLocked([state = m_powerState] {
#ifdef __FreeBSD__
    std::thread([state] { (void)executePowerActionWithState(state, PowerActionKind::Suspend); }).detach();
#else
    (void)executePowerActionWithState(state, PowerActionKind::Suspend);
#endif
  });
  m_lockScreen.prepareForSleep();
  return true;
}
