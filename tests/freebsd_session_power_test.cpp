#include "platform/freebsd/freebsd_session_power.h"
#include "tests/test_check.h"

#include <chrono>
#include <optional>
#include <string>
#include <vector>

namespace {

  using noctalia::platform::freebsd::executePowerAction;
  using noctalia::platform::freebsd::PowerAction;
  using noctalia::platform::freebsd::powerActionFromName;
  using noctalia::platform::freebsd::PowerActionOps;

  struct RecordedCall {
    std::vector<std::string> args;
    std::optional<std::chrono::milliseconds> timeout;
  };

} // namespace

int main() {
  {
    TEST_CHECK(powerActionFromName("suspend") == PowerAction::Suspend);
    TEST_CHECK(powerActionFromName("reboot") == PowerAction::Reboot);
    TEST_CHECK(powerActionFromName("shutdown") == PowerAction::Shutdown);
    TEST_CHECK(!powerActionFromName("reboot_uefi").has_value());
    TEST_CHECK(!powerActionFromName("logout").has_value());
    TEST_CHECK(!powerActionFromName("").has_value());
  }

  {
    for (const PowerAction action : {PowerAction::Suspend, PowerAction::Reboot, PowerAction::Shutdown}) {
      bool ckCalled = false;
      bool syncCalled = false;
      bool detachedCalled = false;
      const PowerActionOps ops{
          .tryConsoleKit =
              [&ckCalled, action](PowerAction got) {
                ckCalled = (got == action);
                return true;
              },
          .commandExists = [](const char*) { return true; },
          .runSync =
              [&syncCalled](const std::vector<std::string>&, std::optional<std::chrono::milliseconds>) {
                syncCalled = true;
                return process::RunResult{.exitCode = 0};
              },
          .runDetached =
              [&detachedCalled](const std::vector<std::string>&) {
                detachedCalled = true;
                return true;
              },
      };
      TEST_CHECK(executePowerAction(action, ops));
      TEST_CHECK(ckCalled);
      TEST_CHECK(!syncCalled);
      TEST_CHECK(!detachedCalled);
    }
  }

  {
    // When ConsoleKit fails and /sbin/shutdown is 04550 root:operator (unexecutable directly),
    // reboot skips /sbin/shutdown and succeeds on synchronous `sudo -n /sbin/shutdown -r now`.
    std::vector<std::string> probedExecutables;
    std::vector<RecordedCall> syncCalls;
    bool detachedCalled = false;
    const PowerActionOps ops{
        .tryConsoleKit = [](PowerAction) { return false; },
        .commandExists =
            [&probedExecutables](const char* exe) {
              probedExecutables.emplace_back(exe);
              return std::string(exe) == "sudo" || std::string(exe) == "pkexec";
            },
        .runSync =
            [&syncCalls](const std::vector<std::string>& args, std::optional<std::chrono::milliseconds> timeout) {
              syncCalls.push_back(RecordedCall{.args = args, .timeout = timeout});
              return process::RunResult{.exitCode = 0};
            },
        .runDetached =
            [&detachedCalled](const std::vector<std::string>&) {
              detachedCalled = true;
              return true;
            },
    };
    TEST_CHECK(executePowerAction(PowerAction::Reboot, ops));
    TEST_CHECK(syncCalls.size() == 1);
    TEST_CHECK(syncCalls[0].args == std::vector<std::string>({"sudo", "-n", "/sbin/shutdown", "-r", "now"}));
    TEST_CHECK(syncCalls[0].timeout.has_value());
    TEST_CHECK(syncCalls[0].timeout == std::chrono::milliseconds(5000));
    TEST_CHECK(probedExecutables == std::vector<std::string>({"/sbin/shutdown", "sudo"}));
    TEST_CHECK(!detachedCalled);
  }

  {
    // Shutdown falls through sync permission failures (/sbin/shutdown, sudo -n, doas -n) to detached pkexec,
    // invoking beforeInteractiveAuth once before launching pkexec.
    std::vector<RecordedCall> syncCalls;
    std::vector<std::vector<std::string>> detachedCalls;
    int beforeAuthCalls = 0;
    const PowerActionOps ops{
        .tryConsoleKit = [](PowerAction) { return false; },
        .commandExists = [](const char*) { return true; },
        .runSync =
            [&syncCalls](const std::vector<std::string>& args, std::optional<std::chrono::milliseconds> timeout) {
              syncCalls.push_back(RecordedCall{.args = args, .timeout = timeout});
              return process::RunResult{.exitCode = 1, .err = "Operation not permitted"};
            },
        .runDetached =
            [&detachedCalls, &beforeAuthCalls](const std::vector<std::string>& args) {
              TEST_CHECK(beforeAuthCalls == 1);
              detachedCalls.push_back(args);
              return true;
            },
        .beforeInteractiveAuth = [&beforeAuthCalls] { ++beforeAuthCalls; },
    };
    TEST_CHECK(executePowerAction(PowerAction::Shutdown, ops));
    TEST_CHECK(beforeAuthCalls == 1);
    TEST_CHECK(syncCalls.size() == 3);
    TEST_CHECK(syncCalls[0].args == std::vector<std::string>({"/sbin/shutdown", "-p", "now"}));
    TEST_CHECK(syncCalls[1].args == std::vector<std::string>({"sudo", "-n", "/sbin/shutdown", "-p", "now"}));
    TEST_CHECK(syncCalls[2].args == std::vector<std::string>({"doas", "-n", "/sbin/shutdown", "-p", "now"}));
    TEST_CHECK(detachedCalls.size() == 1);
    TEST_CHECK(detachedCalls[0] == std::vector<std::string>({"pkexec", "/sbin/shutdown", "-p", "now"}));
  }

  {
    // ConsoleKit and sync success paths do not trigger beforeInteractiveAuth.
    int beforeAuthCalls = 0;
    const PowerActionOps ckOps{
        .tryConsoleKit = [](PowerAction) { return true; },
        .beforeInteractiveAuth = [&beforeAuthCalls] { ++beforeAuthCalls; },
    };
    TEST_CHECK(executePowerAction(PowerAction::Reboot, ckOps));
    TEST_CHECK(beforeAuthCalls == 0);

    const PowerActionOps syncOps{
        .tryConsoleKit = [](PowerAction) { return false; },
        .commandExists = [](const char*) { return true; },
        .runSync = [](const std::vector<std::string>&,
                      std::optional<std::chrono::milliseconds>) { return process::RunResult{.exitCode = 0}; },
        .beforeInteractiveAuth = [&beforeAuthCalls] { ++beforeAuthCalls; },
    };
    TEST_CHECK(executePowerAction(PowerAction::Reboot, syncOps));
    TEST_CHECK(beforeAuthCalls == 0);
  }

  {
    // Suspend passes no timeout (nullopt) to synchronous fallbacks and falls through cleanly.
    std::vector<RecordedCall> syncCalls;
    std::vector<std::vector<std::string>> detachedCalls;
    const PowerActionOps ops{
        .tryConsoleKit = [](PowerAction) { return false; },
        .commandExists = [](const char*) { return true; },
        .runSync =
            [&syncCalls](const std::vector<std::string>& args, std::optional<std::chrono::milliseconds> timeout) {
              syncCalls.push_back(RecordedCall{.args = args, .timeout = timeout});
              return process::RunResult{.exitCode = 1};
            },
        .runDetached =
            [&detachedCalls](const std::vector<std::string>& args) {
              detachedCalls.push_back(args);
              return true;
            },
    };
    TEST_CHECK(executePowerAction(PowerAction::Suspend, ops));
    TEST_CHECK(syncCalls.size() == 6);
    for (const RecordedCall& call : syncCalls) {
      TEST_CHECK(!call.timeout.has_value());
    }
    TEST_CHECK(syncCalls[0].args == std::vector<std::string>({"/usr/sbin/zzz"}));
    TEST_CHECK(syncCalls[1].args == std::vector<std::string>({"/usr/sbin/acpiconf", "-s", "3"}));
    TEST_CHECK(detachedCalls.size() == 1);
    TEST_CHECK(detachedCalls[0] == std::vector<std::string>({"pkexec", "/usr/sbin/acpiconf", "-s", "3"}));
  }

  {
    // S0ix suspend prefers /usr/local/libexec/asus-s0ix-sleep via sudo when present, skipping ConsoleKit/S3.
    bool ckCalled = false;
    std::vector<RecordedCall> syncCalls;
    bool detachedCalled = false;
    const PowerActionOps ops{
        .tryConsoleKit =
            [&ckCalled](PowerAction) {
              ckCalled = true;
              return true;
            },
        .commandExists =
            [](const char* exe) {
              return std::string(exe) == "/usr/local/libexec/asus-s0ix-sleep" || std::string(exe) == "sudo";
            },
        .runSync =
            [&syncCalls](const std::vector<std::string>& args, std::optional<std::chrono::milliseconds> timeout) {
              syncCalls.push_back(RecordedCall{.args = args, .timeout = timeout});
              const int exitCode = args.front() == "sudo" ? 0 : 1;
              return process::RunResult{.exitCode = exitCode};
            },
        .runDetached =
            [&detachedCalled](const std::vector<std::string>&) {
              detachedCalled = true;
              return true;
            },
        .isS0ixSuspendReady = [] { return true; },
    };
    TEST_CHECK(executePowerAction(PowerAction::Suspend, ops));
    TEST_CHECK(!ckCalled);
    TEST_CHECK(syncCalls.size() == 2);
    TEST_CHECK(syncCalls[0].args == std::vector<std::string>({"/usr/local/libexec/asus-s0ix-sleep"}));
    TEST_CHECK(syncCalls[1].args == std::vector<std::string>({"sudo", "-n", "/usr/local/libexec/asus-s0ix-sleep"}));
    TEST_CHECK(!syncCalls[1].timeout.has_value());
    TEST_CHECK(!detachedCalled);
  }

  {
    // S0ix suspend without helper falls through sysctl variants to detached pkexec sysctl trigger.
    std::vector<RecordedCall> syncCalls;
    std::vector<std::vector<std::string>> detachedCalls;
    int beforeAuthCalls = 0;
    const PowerActionOps ops{
        .tryConsoleKit = [](PowerAction) { return false; },
        .commandExists = [](const char* exe) { return std::string(exe) != "/usr/local/libexec/asus-s0ix-sleep"; },
        .runSync =
            [&syncCalls](const std::vector<std::string>& args, std::optional<std::chrono::milliseconds> timeout) {
              syncCalls.push_back(RecordedCall{.args = args, .timeout = timeout});
              return process::RunResult{.exitCode = 1};
            },
        .runDetached =
            [&detachedCalls, &beforeAuthCalls](const std::vector<std::string>& args) {
              TEST_CHECK(beforeAuthCalls == 1);
              detachedCalls.push_back(args);
              return true;
            },
        .beforeInteractiveAuth = [&beforeAuthCalls] { ++beforeAuthCalls; },
        .isS0ixSuspendReady = [] { return true; },
    };
    TEST_CHECK(executePowerAction(PowerAction::Suspend, ops));
    TEST_CHECK(syncCalls.size() == 3);
    TEST_CHECK(syncCalls[0].args == std::vector<std::string>({"/sbin/sysctl", "dev.asus_s0ix.trigger_test=1"}));
    TEST_CHECK(
        syncCalls[1].args == std::vector<std::string>({"sudo", "-n", "/sbin/sysctl", "dev.asus_s0ix.trigger_test=1"})
    );
    TEST_CHECK(
        syncCalls[2].args == std::vector<std::string>({"doas", "-n", "/sbin/sysctl", "dev.asus_s0ix.trigger_test=1"})
    );
    TEST_CHECK(detachedCalls.size() == 1);
    TEST_CHECK(
        detachedCalls[0] == std::vector<std::string>({"pkexec", "/sbin/sysctl", "dev.asus_s0ix.trigger_test=1"})
    );
  }

  {
    // Returns false when ConsoleKit fails and no fallback succeeds.
    const PowerActionOps ops{
        .tryConsoleKit = [](PowerAction) { return false; },
        .commandExists = [](const char*) { return false; },
        .runSync = [](const std::vector<std::string>&,
                      std::optional<std::chrono::milliseconds>) { return process::RunResult{.exitCode = 1}; },
        .runDetached = [](const std::vector<std::string>&) { return false; },
    };
    TEST_CHECK(!executePowerAction(PowerAction::Reboot, ops));
    TEST_CHECK(!executePowerAction(PowerAction::Shutdown, ops));
    TEST_CHECK(!executePowerAction(PowerAction::Suspend, ops));
  }

  return 0;
}
