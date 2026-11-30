#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <sys/types.h>

class SystemBus;

class FreebsdAccountsImpl {
public:
  using ChangeCallback = std::function<void()>;

  static constexpr bool kSupported = true;

  FreebsdAccountsImpl();
  explicit FreebsdAccountsImpl(SystemBus& /*bus*/) : FreebsdAccountsImpl() {}

  void setChangeCallback(ChangeCallback callback);

  uid_t sessionUid() const noexcept { return m_sessionUid; }
  const std::string& iconFile() const noexcept { return m_iconFile; }

  [[nodiscard]] bool setIconFile(std::string_view filename);

private:
  void refreshIconFile();
  void emitChangedIfNeeded(std::string_view nextIconFile);

  uid_t m_sessionUid = 0;
  std::string m_iconFile;
  ChangeCallback m_changeCallback;
};
