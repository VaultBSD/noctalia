#include "config/config_types.h"
#include "shell/settings/settings_registry.h"
#include "tests/test_check.h"

#include <algorithm>
#include <string>
#include <variant>
#include <vector>

namespace {

  const settings::SettingEntry*
  findEntry(const std::vector<settings::SettingEntry>& entries, const std::vector<std::string>& path) {
    const auto it = std::ranges::find_if(entries, [&](const settings::SettingEntry& e) { return e.path == path; });
    return it != entries.end() ? &*it : nullptr;
  }

  bool isVisible(const settings::SettingEntry* entry, const Config& cfg) {
    return entry != nullptr && (!entry->visibleWhen || entry->visibleWhen(cfg));
  }

} // namespace

int main() {
  Config cfg;
  const auto registry = settings::buildSettingsRegistry(cfg, nullptr);

  const auto* autostart = findEntry(registry, {"shell", "kwallet_autostart"});
  TEST_CHECK(autostart != nullptr);
  TEST_CHECK(autostart->section == settings::SettingsSection::Security);
  TEST_CHECK(autostart->group == "authentication");
  TEST_CHECK(isVisible(autostart, cfg));
  const auto* autostartToggle = std::get_if<settings::ToggleSetting>(&autostart->control);
  TEST_CHECK(autostartToggle != nullptr && !autostartToggle->checked);

  const auto* unlock = findEntry(registry, {"lockscreen", "unlock_kwallet"});
  const auto* lockOnLock = findEntry(registry, {"lockscreen", "lock_kwallet_on_lock"});
  TEST_CHECK(unlock != nullptr);
  TEST_CHECK(lockOnLock != nullptr);
  TEST_CHECK(unlock->section == settings::SettingsSection::LockScreen);
  TEST_CHECK(unlock->group == "general");
  TEST_CHECK(lockOnLock->section == settings::SettingsSection::LockScreen);
  TEST_CHECK(lockOnLock->group == "general");

  // Defaults: lockscreen.enabled = true, lockscreen.unlockKwallet = false.
  TEST_CHECK(isVisible(unlock, cfg));
  TEST_CHECK(!isVisible(lockOnLock, cfg));

  // Enabling unlockKwallet reveals lockKwalletOnLock when lockscreen is enabled.
  cfg.lockscreen.unlockKwallet = true;
  TEST_CHECK(isVisible(unlock, cfg));
  TEST_CHECK(isVisible(lockOnLock, cfg));

  // Disabling lockscreen hides both.
  cfg.lockscreen.enabled = false;
  TEST_CHECK(!isVisible(unlock, cfg));
  TEST_CHECK(!isVisible(lockOnLock, cfg));

  cfg.lockscreen.unlockKwallet = false;
  TEST_CHECK(!isVisible(unlock, cfg));
  TEST_CHECK(!isVisible(lockOnLock, cfg));

  // Verify initial toggle state reflects configured values.
  cfg.shell.kwalletAutostart = true;
  cfg.lockscreen.enabled = true;
  cfg.lockscreen.unlockKwallet = true;
  cfg.lockscreen.lockKwalletOnLock = true;
  const auto updatedRegistry = settings::buildSettingsRegistry(cfg, nullptr);
  const auto* autostartUpdated =
      std::get_if<settings::ToggleSetting>(&findEntry(updatedRegistry, {"shell", "kwallet_autostart"})->control);
  const auto* unlockUpdated =
      std::get_if<settings::ToggleSetting>(&findEntry(updatedRegistry, {"lockscreen", "unlock_kwallet"})->control);
  const auto* lockOnLockUpdated = std::get_if<settings::ToggleSetting>(
      &findEntry(updatedRegistry, {"lockscreen", "lock_kwallet_on_lock"})->control
  );
  TEST_CHECK(autostartUpdated != nullptr && autostartUpdated->checked);
  TEST_CHECK(unlockUpdated != nullptr && unlockUpdated->checked);
  TEST_CHECK(lockOnLockUpdated != nullptr && lockOnLockUpdated->checked);

  return 0;
}
