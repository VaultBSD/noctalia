#include "config/state_store.h"
#include "system/power_state_persistence.h"
#include "tests/test_check.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace {

  std::filesystem::path uniqueTestDir() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    return std::filesystem::temp_directory_path() / ("noctalia-power-persistence-test-" + std::to_string(now));
  }

  struct Harness {
    std::filesystem::path dir;
    StateStore store;
    std::vector<std::string> appliedProfiles;
    std::vector<std::uint32_t> appliedThresholds;
    bool failApply = false;
    PowerStatePersistence persistence;

    Harness()
        : dir(uniqueTestDir()), store(dir / "state.toml"),
          persistence(
              {.readSavedProfile = [this] { return store.stringValue("power", "profile"); },
               .writeSavedProfile = [this](std::string_view p) { (void)store.setString("power", "profile", p); },
               .readSavedChargeEndThreshold = [this] { return store.intValue("power", "charge_end_threshold"); },
               .writeSavedChargeEndThreshold =
                   [this](std::int64_t v) { (void)store.setInt("power", "charge_end_threshold", v); },
               .applyProfile =
                   [this](std::string_view p) {
                     appliedProfiles.emplace_back(p);
                     return !failApply;
                   },
               .applyChargeEndThreshold =
                   [this](std::uint32_t v) {
                     appliedThresholds.push_back(v);
                     return !failApply;
                   }}
          ) {
      std::filesystem::remove_all(dir);
      store.load();
    }

    ~Harness() { std::filesystem::remove_all(dir); }
  };

  void restoresSavedProfileOnceAndRespectsExternalChanges() {
    Harness h;
    TEST_CHECK(h.store.setString("power", "profile", "performance"));

    PowerProfilesState state{
        .activeProfile = "balanced",
        .profiles = {"power-saver", "balanced", "performance"},
        .performanceInhibited = {},
    };
    PowerChargeLimitState cl;

    // Before snapshot: nothing happens.
    h.persistence.onPowerProfilesChanged(state, PowerProfilesChangeOrigin::External, false, cl, false);
    TEST_CHECK(!h.persistence.restoredPowerProfile());
    TEST_CHECK(h.appliedProfiles.empty());

    // First snapshot with profiles: restores saved profile once.
    h.persistence.onPowerProfilesChanged(state, PowerProfilesChangeOrigin::External, true, cl, false);
    TEST_CHECK(h.persistence.restoredPowerProfile());
    TEST_CHECK(h.appliedProfiles == std::vector<std::string>{"performance"});

    // External change (e.g. powerprofilesctl / AC switch): must NOT overwrite saved preference or restore again.
    state.activeProfile = "power-saver";
    h.persistence.onPowerProfilesChanged(state, PowerProfilesChangeOrigin::External, true, cl, false);
    TEST_CHECK(h.appliedProfiles.size() == 1);
    TEST_CHECK(h.store.stringValue("power", "profile") == "performance");

    // Noctalia-initiated change: updates saved profile.
    state.activeProfile = "balanced";
    h.persistence.onPowerProfilesChanged(state, PowerProfilesChangeOrigin::Noctalia, true, cl, false);
    TEST_CHECK(h.store.stringValue("power", "profile") == "balanced");
  }

  void ignoresUnknownOrMatchingSavedProfile() {
    {
      Harness h;
      TEST_CHECK(h.store.setString("power", "profile", "turbo-invalid"));
      const PowerProfilesState state{
          .activeProfile = "balanced",
          .profiles = {"balanced", "performance"},
          .performanceInhibited = {},
      };
      h.persistence.onPowerProfilesChanged(state, PowerProfilesChangeOrigin::External, true, {}, false);
      TEST_CHECK(h.persistence.restoredPowerProfile());
      TEST_CHECK(h.appliedProfiles.empty());
    }
    {
      Harness h;
      TEST_CHECK(h.store.setString("power", "profile", "balanced"));
      const PowerProfilesState state{
          .activeProfile = "balanced",
          .profiles = {"balanced", "performance"},
          .performanceInhibited = {},
      };
      h.persistence.onPowerProfilesChanged(state, PowerProfilesChangeOrigin::External, true, {}, false);
      TEST_CHECK(h.persistence.restoredPowerProfile());
      TEST_CHECK(h.appliedProfiles.empty());
    }
  }

  void restoresAndSavesChargeLimitWithinBounds() {
    Harness h;
    TEST_CHECK(h.store.setInt("power", "charge_end_threshold", 80));

    const PowerProfilesState state{
        .activeProfile = "balanced",
        .profiles = {"balanced"},
        .performanceInhibited = {},
    };
    PowerChargeLimitState cl;
    cl.supported = false;

    // Unsupported initially: wait until supported becomes true.
    h.persistence.onPowerProfilesChanged(state, PowerProfilesChangeOrigin::External, true, cl, true);
    TEST_CHECK(!h.persistence.restoredChargeLimit());
    TEST_CHECK(h.appliedThresholds.empty());

    // Supported becomes true: restores 80%.
    cl.supported = true;
    cl.minEndThreshold = 40U;
    cl.maxEndThreshold = 100U;
    cl.endThreshold = 100U;
    h.persistence.onPowerProfilesChanged(state, PowerProfilesChangeOrigin::External, true, cl, true);
    TEST_CHECK(h.persistence.restoredChargeLimit());
    TEST_CHECK(h.appliedThresholds == std::vector<std::uint32_t>{80U});

    // External change later must not re-apply.
    cl.endThreshold = 90U;
    h.persistence.onPowerProfilesChanged(state, PowerProfilesChangeOrigin::External, true, cl, true);
    TEST_CHECK(h.appliedThresholds.size() == 1);
    TEST_CHECK(h.store.intValue("power", "charge_end_threshold") == std::int64_t{80});

    // Noctalia charge limit success saves new value.
    h.persistence.onChargeLimitChanged(75U);
    TEST_CHECK(h.store.intValue("power", "charge_end_threshold") == std::int64_t{75});
  }

  void skipsOutOfRangeChargeLimitAndHandlesFailureSilently() {
    {
      Harness h;
      TEST_CHECK(h.store.setInt("power", "charge_end_threshold", 20));
      PowerChargeLimitState cl{
          .supported = true, .endThreshold = 100U, .minEndThreshold = 40U, .maxEndThreshold = 100U
      };
      h.persistence.onPowerProfilesChanged({}, PowerProfilesChangeOrigin::External, false, cl, true);
      TEST_CHECK(h.persistence.restoredChargeLimit());
      TEST_CHECK(h.appliedThresholds.empty());
    }
    {
      Harness h;
      h.failApply = true;
      TEST_CHECK(h.store.setInt("power", "charge_end_threshold", 85));
      PowerChargeLimitState cl{
          .supported = true, .endThreshold = 100U, .minEndThreshold = 40U, .maxEndThreshold = 100U
      };
      h.persistence.onPowerProfilesChanged({}, PowerProfilesChangeOrigin::External, false, cl, true);
      TEST_CHECK(h.persistence.restoredChargeLimit());
      TEST_CHECK(h.appliedThresholds == std::vector<std::uint32_t>{85U});
    }
  }

} // namespace

int main() {
  restoresSavedProfileOnceAndRespectsExternalChanges();
  ignoresUnknownOrMatchingSavedProfile();
  restoresAndSavesChargeLimitWithinBounds();
  skipsOutOfRangeChargeLimitAndHandlesFailureSilently();
  return 0;
}
