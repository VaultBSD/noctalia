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
  cfg.cursor.themeAware = false;
  cfg.wallpaper.themeAware = false;

  settings::RegistryEnvironment env;
  env.availableOutputs.push_back(settings::SelectOption{.value = "DP-1", .label = "DP-1"});
  env.cursorThemes.push_back(settings::SelectOption{.value = "Bibata-Modern-Ice", .label = "Bibata Modern Ice"});

  const auto registry = settings::buildSettingsRegistry(cfg, nullptr, nullptr, env);

  const auto* cursorLight = findEntry(registry, {"cursor", "light_theme"});
  const auto* cursorDark = findEntry(registry, {"cursor", "dark_theme"});
  TEST_CHECK(isVisible(cursorLight, cfg));
  TEST_CHECK(isVisible(cursorDark, cfg));

  const auto* lightPicker = std::get_if<settings::SearchPickerSetting>(&cursorLight->control);
  const auto* darkPicker = std::get_if<settings::SearchPickerSetting>(&cursorDark->control);
  TEST_CHECK(lightPicker != nullptr && !lightPicker->keepOpenOnSelect);
  TEST_CHECK(darkPicker != nullptr && !darkPicker->keepOpenOnSelect);

  const auto* wpLight = findEntry(registry, {"wallpaper", "wallpaper_light"});
  const auto* wpDark = findEntry(registry, {"wallpaper", "wallpaper_dark"});
  const auto* monWpLight = findEntry(registry, {"wallpaper", "monitor", "DP-1", "wallpaper_light"});
  const auto* monWpDark = findEntry(registry, {"wallpaper", "monitor", "DP-1", "wallpaper_dark"});
  TEST_CHECK(isVisible(wpLight, cfg));
  TEST_CHECK(isVisible(wpDark, cfg));
  TEST_CHECK(isVisible(monWpLight, cfg));
  TEST_CHECK(isVisible(monWpDark, cfg));

  // Companion theme_aware auto-enablement checks
  TEST_CHECK(
      settings::companionThemeAwarePathForVariantOverride({"cursor", "light_theme"}, std::string("Bibata-Modern-Ice"))
      == std::optional<std::vector<std::string>>{{"cursor", "theme_aware"}}
  );
  TEST_CHECK(
      settings::companionThemeAwarePathForVariantOverride({"cursor", "dark_theme"}, std::string("Adwaita"))
      == std::optional<std::vector<std::string>>{{"cursor", "theme_aware"}}
  );
  TEST_CHECK(
      !settings::companionThemeAwarePathForVariantOverride({"cursor", "light_theme"}, std::string("")).has_value()
  );
  TEST_CHECK(
      !settings::companionThemeAwarePathForVariantOverride({"cursor", "dark_theme"}, std::string("   \t")).has_value()
  );
  TEST_CHECK(
      !settings::companionThemeAwarePathForVariantOverride({"cursor", "theme"}, std::string("Adwaita")).has_value()
  );

  TEST_CHECK(
      settings::companionThemeAwarePathForVariantOverride(
          {"wallpaper", "wallpaper_light"}, std::string("/tmp/light.png")
      )
      == std::optional<std::vector<std::string>>{{"wallpaper", "theme_aware"}}
  );
  TEST_CHECK(
      settings::companionThemeAwarePathForVariantOverride({"wallpaper", "wallpaper_dark"}, std::string("/tmp/dark.png"))
      == std::optional<std::vector<std::string>>{{"wallpaper", "theme_aware"}}
  );
  TEST_CHECK(
      settings::companionThemeAwarePathForVariantOverride(
          {"wallpaper", "monitor", "DP-1", "wallpaper_light"}, std::string("/tmp/dp1-light.png")
      )
      == std::optional<std::vector<std::string>>{{"wallpaper", "theme_aware"}}
  );
  TEST_CHECK(
      settings::companionThemeAwarePathForVariantOverride(
          {"wallpaper", "monitor", "DP-1", "wallpaper_dark"}, std::string("/tmp/dp1-dark.png")
      )
      == std::optional<std::vector<std::string>>{{"wallpaper", "theme_aware"}}
  );
  TEST_CHECK(!settings::companionThemeAwarePathForVariantOverride({"wallpaper", "wallpaper_light"}, std::string(""))
                  .has_value());
  TEST_CHECK(!settings::companionThemeAwarePathForVariantOverride({"wallpaper", "wallpaper_dark"}, std::string("   \n"))
                  .has_value());
  TEST_CHECK(!settings::companionThemeAwarePathForVariantOverride({"wallpaper", "directory"}, std::string("/tmp/pics"))
                  .has_value());

  return 0;
}
