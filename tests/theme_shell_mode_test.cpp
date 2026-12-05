// [theme].mode is the app-facing mode: it is what the resolved callback carries to templates,
// the GTK color scheme, and theme_mode_changed hooks. [theme].shell_mode pins the palette
// Noctalia itself renders with, without moving the app-facing mode.

#include "config/config_service.h"
#include "core/deferred_call.h"
#include "net/http_client.h"
#include "shell/wallpaper/wallpaper.h"
#include "shell/wallpaper/wallpaper_paths.h"
#include "system/cursor_theme_service.h"
#include "tests/test_check.h"
#include "theme/theme_service.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <unistd.h>

namespace {

  struct Resolution {
    std::string appliedMode; // mode handed to the resolved callback
    std::string mode;        // ThemeService::resolvedMode()
    std::string shellMode;   // ThemeService::resolvedShellMode()
    bool shellLight = false; // ThemeService::isLightMode()
    ThemeMode variantMode = ThemeMode::Dark;
    std::string cursorTheme;
    std::string wallpaperDir;
  };

  Resolution resolve(const std::filesystem::path& overridesPath, std::string_view themeToml) {
    {
      std::ofstream out(overridesPath, std::ios::trunc);
      out << themeToml;
    }

    ConfigService config;
    HttpClient http;
    noctalia::theme::ThemeService theme(config, http);

    Resolution result;
    theme.setResolvedCallback([&result](const noctalia::theme::GeneratedPalette&, std::string_view mode) {
      result.appliedMode = std::string(mode);
    });
    theme.apply();
    for (auto& call : DeferredCall::takePending()) {
      call();
    }

    result.mode = std::string(theme.resolvedMode());
    result.shellMode = std::string(theme.resolvedShellMode());
    result.shellLight = theme.isLightMode();
    result.variantMode = Wallpaper::resolveVariantThemeMode(&theme, &config);

    CursorConfig cursorCfg;
    cursorCfg.themeAware = true;
    cursorCfg.theme = "FallbackCursor";
    cursorCfg.lightTheme = "LightCursor";
    cursorCfg.darkTheme = "DarkCursor";
    result.cursorTheme = resolveEffectiveCursorTheme(cursorCfg, theme.resolvedMode() == "light");

    WallpaperConfig wpCfg;
    wpCfg.directory = "/tmp/wp-fallback";
    wpCfg.directoryLight = "/tmp/wp-light";
    wpCfg.directoryDark = "/tmp/wp-dark";
    result.wallpaperDir = wallpaper::resolveGlobalWallpaperDirectory(wpCfg, result.variantMode);
    return result;
  }

} // namespace

int main() {
  const std::filesystem::path root =
      std::filesystem::temp_directory_path() / ("noctalia-theme-shell-mode-" + std::to_string(::getpid()));
  std::filesystem::remove_all(root);
  std::filesystem::create_directories(root / "config" / "noctalia");
  std::filesystem::create_directories(root / "state" / "noctalia");
  std::filesystem::create_directories(root / "data");
  ::setenv("NOCTALIA_CONFIG_HOME", (root / "config").c_str(), 1);
  ::setenv("NOCTALIA_STATE_HOME", (root / "state").c_str(), 1);
  ::setenv("NOCTALIA_DATA_HOME", (root / "data").c_str(), 1);

  // ConfigService reads its persisted overrides from <state dir>/settings.toml, the same file
  // the settings GUI writes.
  const std::filesystem::path overrides = root / "state" / "noctalia" / "settings.toml";
  // follow: one mode drives Noctalia and apps together.
  {
    const Resolution r = resolve(overrides, "[theme]\nmode = \"light\"\nshell_mode = \"follow\"\n");
    TEST_CHECK(r.mode == "light");
    TEST_CHECK(r.shellMode == "light");
    TEST_CHECK(r.shellLight);
    TEST_CHECK(r.appliedMode == "light");
  }

  // Pinned dark shell, light apps: only the shell palette is held back; cursor, variant, & directory follow desktop
  // mode.
  {
    const Resolution r = resolve(overrides, "[theme]\nmode = \"light\"\nshell_mode = \"dark\"\n");
    TEST_CHECK(r.mode == "light");
    TEST_CHECK(r.shellMode == "dark");
    TEST_CHECK(!r.shellLight);
    TEST_CHECK(r.appliedMode == "light");
    TEST_CHECK(r.variantMode == ThemeMode::Light);
    TEST_CHECK(r.cursorTheme == "LightCursor");
    TEST_CHECK(r.wallpaperDir == "/tmp/wp-light");
  }

  // The inverse pinning, so a light shell cannot leak into apps, cursor, variant, or wallpaper directory.
  {
    const Resolution r = resolve(overrides, "[theme]\nmode = \"dark\"\nshell_mode = \"light\"\n");
    TEST_CHECK(r.mode == "dark");
    TEST_CHECK(r.shellMode == "light");
    TEST_CHECK(r.shellLight);
    TEST_CHECK(r.appliedMode == "dark");
    TEST_CHECK(r.variantMode == ThemeMode::Dark);
    TEST_CHECK(r.cursorTheme == "DarkCursor");
    TEST_CHECK(r.wallpaperDir == "/tmp/wp-dark");
  }

  // An unset shell_mode behaves like follow.
  {
    const Resolution r = resolve(overrides, "[theme]\nmode = \"dark\"\n");
    TEST_CHECK(r.mode == "dark");
    TEST_CHECK(r.shellMode == "dark");
    TEST_CHECK(!r.shellLight);
    TEST_CHECK(r.appliedMode == "dark");
    TEST_CHECK(r.variantMode == ThemeMode::Dark);
  }

  // Fallback when ThemeService is null: Auto falls back to Dark, explicit Light stays Light.
  {
    {
      std::ofstream out(overrides, std::ios::trunc);
      out << "[theme]\nmode = \"auto\"\n";
    }
    ConfigService cfgAuto;
    TEST_CHECK(Wallpaper::resolveVariantThemeMode(nullptr, &cfgAuto) == ThemeMode::Dark);

    {
      std::ofstream out(overrides, std::ios::trunc);
      out << "[theme]\nmode = \"light\"\nshell_mode = \"dark\"\n";
    }
    ConfigService cfgLight;
    TEST_CHECK(Wallpaper::resolveVariantThemeMode(nullptr, &cfgLight) == ThemeMode::Light);
  }

  std::filesystem::remove_all(root);
  return 0;
}
