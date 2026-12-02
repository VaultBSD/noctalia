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
  // Shown while a reboot/shutdown request is in flight so the user gets immediate
  // visual feedback and input is blocked; cleared if the power request fails.
  std::function<void(std::string_view action)> onPowerTransitionStarted;
  std::function<void()> onPowerTransitionFailed;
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
