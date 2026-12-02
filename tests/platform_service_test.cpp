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
#include "platform/freebsd/freebsd_power_profiles_impl.h"
#include "platform/freebsd/freebsd_power_profiles_stub.h"
#include "tests/test_check.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <sdbus-c++/Types.h>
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

  struct MutablePollableService {
    static constexpr bool kSupported = true;

    int watchFd() const noexcept { return fd; }
    void dispatchWatch() { ++dispatches; }

    int fd = -1;
    int dispatches = 0;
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
    // If watchFd() opens after addPollFds() ran, dispatch() must not index out of bounds or
    // inspect another poll source's pollfd.
    MutablePollableService svc;
    noctalia::platform::ServicePollSource<MutablePollableService> source(svc);
    std::vector<pollfd> fds;
    source.addPollFds(fds);
    TEST_CHECK(fds.empty());

    svc.fd = 99;
    source.dispatch(fds, 0);
    TEST_CHECK(svc.dispatches == 0);

    std::vector<pollfd> unrelatedFds{{.fd = 123, .events = POLLIN, .revents = POLLIN}};
    source.dispatch(unrelatedFds, 0);
    TEST_CHECK(svc.dispatches == 0);

    fds.clear();
    source.addPollFds(fds);
    TEST_CHECK(fds.size() == 1);
    TEST_CHECK(fds[0].fd == 99);
    fds[0].revents = POLLERR;
    source.dispatch(fds, 0);
    TEST_CHECK(svc.dispatches == 1);

    fds[0].revents = POLLHUP;
    source.dispatch(fds, 0);
    TEST_CHECK(svc.dispatches == 2);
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
  static_assert(PowerProfilesService::kSupported);
  static_assert(PowerProfilesService::kChargeLimitSupported);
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
  static_assert(!PowerProfilesService::kChargeLimitSupported);
  static_assert(LogindService::kSupported);
  static_assert(ModemManagerService::kSupported);
#endif

  static_assert(noctalia::platform::PowerProfilesBackend<UpowerPowerProfilesImpl>);
  static_assert(noctalia::platform::PowerProfilesBackend<FreebsdPowerProfilesImpl>);
  static_assert(noctalia::platform::PowerProfilesBackend<FreebsdPowerProfilesStubImpl>);
  static_assert(!UpowerPowerProfilesImpl::kChargeLimitSupported);
  static_assert(FreebsdPowerProfilesImpl::kChargeLimitSupported);

  {
    PowerChargeLimitState prev;
    prev.requestPending = true;
    prev.operationError = PowerChargeLimitError::Failed;

    std::map<std::string, sdbus::Variant> emptyProps;
    const auto unsupported = FreebsdPowerProfilesImpl::decodeChargeLimitProperties(emptyProps, prev);
    TEST_CHECK(!unsupported.supported);
    TEST_CHECK(unsupported.operationError == PowerChargeLimitError::None);

    std::map<std::string, sdbus::Variant> invalidRange;
    invalidRange.emplace("Supported", sdbus::Variant{true});
    invalidRange.emplace("MinEndThreshold", sdbus::Variant{std::uint32_t{90}});
    invalidRange.emplace("MaxEndThreshold", sdbus::Variant{std::uint32_t{60}});
    invalidRange.emplace("EndThreshold", sdbus::Variant{std::uint32_t{80}});
    TEST_CHECK(!FreebsdPowerProfilesImpl::decodeChargeLimitProperties(invalidRange, prev).supported);

    std::map<std::string, sdbus::Variant> missingEnd;
    missingEnd.emplace("Supported", sdbus::Variant{true});
    missingEnd.emplace("MinEndThreshold", sdbus::Variant{std::uint32_t{40}});
    missingEnd.emplace("MaxEndThreshold", sdbus::Variant{std::uint32_t{100}});
    TEST_CHECK(!FreebsdPowerProfilesImpl::decodeChargeLimitProperties(missingEnd, prev).supported);

    std::map<std::string, sdbus::Variant> validProps;
    validProps.emplace("Supported", sdbus::Variant{true});
    validProps.emplace("MinEndThreshold", sdbus::Variant{std::uint32_t{40}});
    validProps.emplace("MaxEndThreshold", sdbus::Variant{std::uint32_t{100}});
    validProps.emplace("EndThreshold", sdbus::Variant{std::uint32_t{80}});
    const auto decoded = FreebsdPowerProfilesImpl::decodeChargeLimitProperties(validProps, prev);
    TEST_CHECK(decoded.supported);
    TEST_CHECK(decoded.minEndThreshold == 40U);
    TEST_CHECK(decoded.maxEndThreshold == 100U);
    TEST_CHECK(decoded.endThreshold == 80U);
    TEST_CHECK(decoded.requestPending);
    TEST_CHECK(decoded.operationError == PowerChargeLimitError::Failed);

    PowerChargeLimitState externalPrev;
    externalPrev.endThreshold = 90U;
    externalPrev.requestPending = false;
    externalPrev.operationError = PowerChargeLimitError::Failed;
    const auto externalCleared = FreebsdPowerProfilesImpl::decodeChargeLimitProperties(validProps, externalPrev);
    TEST_CHECK(externalCleared.operationError == PowerChargeLimitError::None);
  }

  return 0;
}
