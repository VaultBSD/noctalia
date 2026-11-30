#pragma once

#include <functional>

class SystemBus;

class FreebsdLogindStubImpl {
public:
  using PrepareForSleepCallback = std::function<void(bool sleeping)>;
  using SessionLockCallback = std::function<void()>;

  static constexpr bool kSupported = false;

  explicit FreebsdLogindStubImpl(SystemBus& /*bus*/) {}

  void setPrepareForSleepCallback(const PrepareForSleepCallback& /*callback*/) {}
  void setLockCallback(const SessionLockCallback& /*callback*/) {}
  void setUnlockCallback(const SessionLockCallback& /*callback*/) {}

  void setSessionLockIntegrationEnabled(bool /*enabled*/) {}
  void setLockBeforeSuspendEnabled(bool /*enabled*/) {}
  void setSessionLockedHint(bool /*locked*/) {}

  bool supportsIdleInhibit() const noexcept { return false; }
  bool hasIdleInhibit() const noexcept { return false; }
  bool acquireIdleInhibit() { return false; }
  void releaseIdleInhibit() {}

  bool acquireSleepDelayInhibit() { return false; }
  void releaseSleepDelayInhibit() {}
};
