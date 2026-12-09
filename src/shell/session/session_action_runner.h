#pragma once

#include "config/config_types.h"

#include <functional>
#include <memory>
#include <string_view>

class CompositorPlatform;
class LockScreen;

struct SessionActionHooks {
  std::function<bool()> onLogout;
  std::function<bool()> onReboot;
  std::function<bool()> onShutdown;
  // Armed before Noctalia-initiated suspend so PrepareForSleep can skip lock-before-sleep.
  std::function<void()> onBeforePlainSuspend;
  std::function<void()> onPlainSuspendAborted;
#ifdef __FreeBSD__
  // Invoked before executing reboot/shutdown on FreeBSD so the shell can show a
  // countdown confirmation prompt. Returns true if confirmation took ownership and
  // will invoke `proceed` later; false to proceed immediately.
  std::function<bool(std::string_view action, std::function<void()> proceed)> onPowerConfirmRequested;
  // Shown while a reboot/shutdown request is in flight so the user gets immediate
  // visual feedback and input is blocked; cleared if the power request fails.
  std::function<void(std::string_view action)> onPowerTransitionStarted;
  std::function<void()> onPowerTransitionFailed;
  // Invoked after a FreeBSD suspend action finishes and the system resumes.
  std::function<void()> onSuspendResumed;
#endif
};

class SessionActionRunner {
public:
  struct PowerState;

  explicit SessionActionRunner(CompositorPlatform& platform, LockScreen& lockScreen, SessionActionHooks hooks = {});
  ~SessionActionRunner();

  SessionActionRunner(const SessionActionRunner&) = delete;
  SessionActionRunner& operator=(const SessionActionRunner&) = delete;
  SessionActionRunner(SessionActionRunner&&) = delete;
  SessionActionRunner& operator=(SessionActionRunner&&) = delete;

  void setHooks(SessionActionHooks hooks);
  void setPowerConfig(const ShellSessionConfig::ShellSessionPowerConfig& power);
  void invoke(const SessionPanelActionConfig& cfg) const;
  bool lock() const;
  bool requestSuspendDetached() const;
  bool requestRebootDetached() const;
  bool requestRebootUefiDetached() const;
  bool requestShutdownDetached() const;
  bool lockThenSuspendDetached() const;

private:
  std::function<bool()> hookFor(std::string_view action) const;

  CompositorPlatform& m_platform;
  LockScreen& m_lockScreen;
  std::shared_ptr<PowerState> m_powerState;
};
