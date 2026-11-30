#include "core/platform_backends.h"
#include "core/platform_service.h"
#include "dbus/accounts/accounts_service.h"
#include "dbus/bluetooth/bluetooth_service.h"
#include "dbus/logind/logind_service.h"
#include "dbus/modem/modem_manager_service.h"
#include "dbus/network/network_service_factory.h"
#include "dbus/power/power_profiles_service.h"
#include "pipewire/pipewire_service.h"
#include "pipewire/sound_player.h"
#include "platform/freebsd/freebsd_accounts_impl.h"
#include "tests/test_check.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <unistd.h>

namespace {

  struct CustomAccountsImpl {
    static constexpr bool kSupported = true;

    explicit CustomAccountsImpl(int tag) : m_tag(tag) {}

    int tag() const noexcept { return m_tag; }

  private:
    int m_tag = 0;
  };

  struct PollableService {
    static constexpr bool kSupported = true;

    int watchFd() const noexcept { return 42; }
    void dispatchWatch() {}
  };

  struct NonPollableService {
    static constexpr bool kSupported = true;
  };

  struct UnsupportedDefaultService {
    static constexpr bool kSupported = false;
  };

  static_assert(noctalia::platform::HasWatchFd<PollableService>);
  static_assert(!noctalia::platform::HasWatchFd<NonPollableService>);
  static_assert(noctalia::platform::HasWatchFd<INetworkService>);

  class ScopedTempHome {
  public:
    ScopedTempHome() {
      const char* prev = std::getenv("HOME");
      m_hadPrevious = prev != nullptr;
      if (m_hadPrevious) {
        m_previous = prev;
      }
      m_dir = std::filesystem::temp_directory_path() / ("noctalia-platform-test-" + std::to_string(::getpid()));
      std::filesystem::remove_all(m_dir);
      std::filesystem::create_directories(m_dir);
      ::setenv("HOME", m_dir.c_str(), 1);
    }

    ~ScopedTempHome() {
      if (m_hadPrevious) {
        ::setenv("HOME", m_previous.c_str(), 1);
      } else {
        ::unsetenv("HOME");
      }
      std::error_code ec;
      std::filesystem::remove_all(m_dir, ec);
    }

    const std::filesystem::path& dir() const noexcept { return m_dir; }

  private:
    std::filesystem::path m_dir;
    std::string m_previous;
    bool m_hadPrevious = false;
  };

} // namespace

int main() {
  {
    noctalia::platform::ServiceShell<CustomAccountsImpl> custom(99);
    TEST_CHECK(custom.kSupported);
    TEST_CHECK(custom.tag() == 99);
    TEST_CHECK(noctalia::platform::makeDefaultIfSupported<CustomAccountsImpl>() == nullptr);
    TEST_CHECK(noctalia::platform::makeDefaultIfSupported<PollableService>() != nullptr);
    TEST_CHECK(noctalia::platform::makeDefaultIfSupported<UnsupportedDefaultService>() == nullptr);
  }

  {
    PollableService pollable;
    noctalia::platform::ServicePollSource<PollableService> source(pollable);
    std::vector<pollfd> fds;
    source.addPollFds(fds);
    TEST_CHECK(fds.size() == 1);
    TEST_CHECK(fds[0].fd == 42);
  }

  {
    ScopedTempHome tempHome;
    const auto initialFace = tempHome.dir() / ".face";
    {
      std::ofstream out(initialFace);
      out << "initial-avatar";
    }

    noctalia::platform::ServiceShell<FreebsdAccountsImpl> accounts;
    TEST_CHECK(accounts.kSupported);
    TEST_CHECK(accounts.sessionUid() == ::getuid());
    TEST_CHECK(accounts.iconFile() == initialFace.string());

    int callbackCount = 0;
    accounts.setChangeCallback([&] { ++callbackCount; });

    const auto replacement = tempHome.dir() / "avatar-src.png";
    {
      std::ofstream out(replacement);
      out << "updated-avatar";
    }

    TEST_CHECK(!accounts.setIconFile(""));
    TEST_CHECK(accounts.setIconFile(replacement.string()));
    TEST_CHECK(callbackCount == 1);
    TEST_CHECK(accounts.iconFile() == initialFace.string());

    std::ifstream in(initialFace);
    std::string stored;
    std::getline(in, stored);
    TEST_CHECK(stored == "updated-avatar");
  }

#ifdef __FreeBSD__
  static_assert(AccountsService::kSupported);
  static_assert(NetworkServiceFactory::kSupported);
  static_assert(PipeWireService::kSupported);
  static_assert(noctalia::platform::AudioServiceBackend<NOCTALIA_AUDIO_SERVICE_IMPL>);
  static_assert(noctalia::platform::SoundOutputBackend<NOCTALIA_SOUND_OUTPUT_IMPL>);
  static_assert(!BluetoothService::kSupported);
  static_assert(!PowerProfilesService::kSupported);
  static_assert(!LogindService::kSupported);
  static_assert(!ModemManagerService::kSupported);
#else
  static_assert(AccountsService::kSupported);
  static_assert(NetworkServiceFactory::kSupported);
  static_assert(PipeWireService::kSupported);
  static_assert(noctalia::platform::AudioServiceBackend<NOCTALIA_AUDIO_SERVICE_IMPL>);
  static_assert(noctalia::platform::SoundOutputBackend<NOCTALIA_SOUND_OUTPUT_IMPL>);
  static_assert(BluetoothService::kSupported);
  static_assert(PowerProfilesService::kSupported);
  static_assert(LogindService::kSupported);
  static_assert(ModemManagerService::kSupported);
#endif

  return 0;
}
