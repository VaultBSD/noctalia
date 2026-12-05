#include "config/config_types.h"
#include "system/cursor_theme_service.h"
#include "tests/test_check.h"

#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

  void writeText(const std::filesystem::path& path, const std::string& content) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::trunc);
    TEST_CHECK(out.is_open());
    out << content;
  }

  std::string readText(const std::filesystem::path& path) {
    std::ifstream in(path);
    TEST_CHECK(in.is_open());
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  }

  void checkDiscoverCursorThemes() {
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / ("noctalia-cursor-discover-" + std::to_string(::getpid()));
    std::filesystem::remove_all(root);

    const std::filesystem::path dirHigh = root / "high";
    const std::filesystem::path dirLow = root / "low";
    std::filesystem::create_directories(dirHigh);
    std::filesystem::create_directories(dirLow);

    // Must be skipped even if it contains cursors/
    std::filesystem::create_directories(dirHigh / "default" / "cursors");

    // Non-cursor icon theme (no cursors/ or hyprcursors/+manifest.hl) must be skipped
    writeText(dirHigh / "Papirus" / "index.theme", "[Icon Theme]\nName=Papirus\n");
    std::filesystem::create_directories(dirHigh / "Papirus" / "16x16");

    // hyprcursors/ without manifest.hl must be skipped
    std::filesystem::create_directories(dirHigh / "BrokenHypr" / "hyprcursors");

    // XCursor-only theme with Hidden=true (Adwaita convention) must be included
    std::filesystem::create_directories(dirHigh / "Adwaita" / "cursors");
    writeText(dirHigh / "Adwaita" / "index.theme", "[Icon Theme]\nName=Adwaita\nComment=GNOME Default\nHidden=true\n");

    // Dual XCursor + Hyprcursor theme in high-priority dir
    std::filesystem::create_directories(dirHigh / "Bibata-Modern-Ice" / "cursors");
    std::filesystem::create_directories(dirHigh / "Bibata-Modern-Ice" / "hyprcursors");
    writeText(
        dirHigh / "Bibata-Modern-Ice" / "manifest.hl",
        "name = Bibata Modern Ice\ndescription = Light cursor\ncursors_directory = hyprcursors\n"
    );

    // Duplicate id in low-priority dir must be ignored in favor of high-priority dir
    std::filesystem::create_directories(dirLow / "Bibata-Modern-Ice" / "cursors");
    writeText(dirLow / "Bibata-Modern-Ice" / "index.theme", "[Icon Theme]\nName=Low Shadow\n");

    // Hyprcursor-only theme in low-priority dir without index.theme
    std::filesystem::create_directories(dirLow / "alpha-hypr" / "hyprcursors");
    writeText(dirLow / "alpha-hypr" / "manifest.hl", "name = alpha-hypr\ndescription = Hyprcursor only\n");

    // XCursor-only theme with no index.theme or manifest.hl falls back to id
    std::filesystem::create_directories(dirLow / "Vanilla-DMZ" / "cursors");

    const std::vector<CursorThemeInfo> themes = discoverCursorThemesInDirs({dirHigh, dirLow});
    TEST_CHECK(themes.size() == 4);

    // Sorted naturally case-insensitively by displayName:
    // Adwaita, alpha-hypr, Bibata Modern Ice, Vanilla-DMZ
    TEST_CHECK(themes[0].id == "Adwaita");
    TEST_CHECK(themes[0].displayName == "Adwaita");
    TEST_CHECK(themes[0].comment == "GNOME Default");
    TEST_CHECK(themes[0].hasXCursor && !themes[0].hasHyprcursor);

    TEST_CHECK(themes[1].id == "alpha-hypr");
    TEST_CHECK(themes[1].displayName == "alpha-hypr");
    TEST_CHECK(themes[1].comment == "Hyprcursor only");
    TEST_CHECK(!themes[1].hasXCursor && themes[1].hasHyprcursor);

    TEST_CHECK(themes[2].id == "Bibata-Modern-Ice");
    TEST_CHECK(themes[2].displayName == "Bibata Modern Ice");
    TEST_CHECK(themes[2].comment == "Light cursor");
    TEST_CHECK(themes[2].directory == dirHigh / "Bibata-Modern-Ice");
    TEST_CHECK(themes[2].hasXCursor && themes[2].hasHyprcursor);

    TEST_CHECK(themes[3].id == "Vanilla-DMZ");
    TEST_CHECK(themes[3].displayName == "Vanilla-DMZ");
    TEST_CHECK(themes[3].hasXCursor && !themes[3].hasHyprcursor);

    std::filesystem::remove_all(root);
  }

  void checkResolveEffectiveCursorTheme() {
    CursorConfig cfg;
    cfg.theme = "FallbackCursor";
    cfg.lightTheme = "LightCursor";
    cfg.darkTheme = "DarkCursor";

    cfg.themeAware = false;
    TEST_CHECK(resolveEffectiveCursorTheme(cfg, true) == "FallbackCursor");
    TEST_CHECK(resolveEffectiveCursorTheme(cfg, false) == "FallbackCursor");

    cfg.themeAware = true;
    TEST_CHECK(resolveEffectiveCursorTheme(cfg, true) == "LightCursor");
    TEST_CHECK(resolveEffectiveCursorTheme(cfg, false) == "DarkCursor");

    cfg.lightTheme.clear();
    TEST_CHECK(resolveEffectiveCursorTheme(cfg, true) == "FallbackCursor");
    TEST_CHECK(resolveEffectiveCursorTheme(cfg, false) == "DarkCursor");

    cfg.theme.clear();
    TEST_CHECK(resolveEffectiveCursorTheme(cfg, true).empty());
  }

  void checkWriteCursorThemeFilesPreservesIniAndClampsSize() {
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / ("noctalia-cursor-write-" + std::to_string(::getpid()));
    std::filesystem::remove_all(root);

    const CursorApplyPaths paths{
        .homeDir = root / "home",
        .xdgConfigHome = root / "config",
    };

    TEST_CHECK(!writeCursorThemeFiles("", 24, paths));

    // Seed existing files with unrelated sections, keys, and comments
    writeText(
        paths.xdgConfigHome / "gtk-3.0" / "settings.ini",
        "# Keep comment\n[Settings]\ngtk-theme-name=Adwaita-dark\ngtk-cursor-theme-name=OldCursor\n\n[Other]\nfoo=bar\n"
    );
    writeText(
        paths.xdgConfigHome / "kcminputrc",
        "[Keyboard]\nRepeatRate=30\n\n[Mouse]\nXLbInptAccelProfileFlat=true\ncursorSize=16\n"
    );

    TEST_CHECK(writeCursorThemeFiles("Bibata-Modern-Classic", 200, paths));

    const std::string xcursorIndex = readText(paths.homeDir / ".icons" / "default" / "index.theme");
    TEST_CHECK(xcursorIndex == "[Icon Theme]\nInherits=Bibata-Modern-Classic\nSize=96\n");

    const std::string gtk3 = readText(paths.xdgConfigHome / "gtk-3.0" / "settings.ini");
    TEST_CHECK(gtk3.contains("# Keep comment"));
    TEST_CHECK(gtk3.contains("gtk-theme-name=Adwaita-dark"));
    TEST_CHECK(gtk3.contains("gtk-cursor-theme-name=Bibata-Modern-Classic"));
    TEST_CHECK(gtk3.contains("gtk-cursor-theme-size=96"));
    TEST_CHECK(gtk3.contains("[Other]\nfoo=bar"));

    const std::string gtk4 = readText(paths.xdgConfigHome / "gtk-4.0" / "settings.ini");
    TEST_CHECK(gtk4 == "[Settings]\ngtk-cursor-theme-name=Bibata-Modern-Classic\ngtk-cursor-theme-size=96\n");

    const std::string kcm = readText(paths.xdgConfigHome / "kcminputrc");
    TEST_CHECK(kcm.contains("[Keyboard]\nRepeatRate=30"));
    TEST_CHECK(kcm.contains("XLbInptAccelProfileFlat=true"));
    TEST_CHECK(kcm.contains("cursorTheme=Bibata-Modern-Classic"));
    TEST_CHECK(kcm.contains("cursorSize=96"));

    // Lower bound clamp check (size < 12 -> 12)
    TEST_CHECK(writeCursorThemeFiles("Adwaita", 4, paths));
    TEST_CHECK(readText(paths.homeDir / ".icons" / "default" / "index.theme").contains("Size=12"));

    std::filesystem::remove_all(root);
  }

  void checkCursorThemeIdValidationAndNonThrowingScan() {
    TEST_CHECK(isValidCursorThemeId("Bibata-Modern-Classic"));
    TEST_CHECK(isValidCursorThemeId("Breeze_Light"));
    TEST_CHECK(isValidCursorThemeId("rose-pine.hypr"));

    for (const std::string bad : {
             std::string(""),
             std::string("."),
             std::string(".."),
             std::string("bad\n[Other]"),
             std::string("bad\rtheme"),
             std::string("bad,theme"),
             std::string("bad;theme"),
             std::string("bad=theme"),
             std::string("bad[theme]"),
             std::string("bad theme"),
             std::string("bad/theme"),
             std::string("bad\\theme"),
             std::string("bad\"theme"),
         }) {
      TEST_CHECK(!isValidCursorThemeId(bad));
    }

    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / ("noctalia-cursor-validate-" + std::to_string(::getpid()));
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);

    const CursorApplyPaths paths{
        .homeDir = root / "home",
        .xdgConfigHome = root / "config",
    };
    TEST_CHECK(!writeCursorThemeFiles("bad\n[Injected]", 24, paths));
    TEST_CHECK(!writeCursorThemeFiles("bad,theme", 24, paths));
    TEST_CHECK(!std::filesystem::exists(paths.homeDir / ".icons" / "default" / "index.theme"));
    TEST_CHECK(!std::filesystem::exists(paths.xdgConfigHome / "gtk-3.0" / "settings.ini"));

    CursorConfig badCfg;
    badCfg.theme = "bad;theme";
    TEST_CHECK(!applyCursorTheme(badCfg, false, {}));

    // Discovery skips invalid theme directory names and handles non-dir / missing paths without throwing.
    const std::filesystem::path scanDir = root / "icons";
    const std::filesystem::path notADir = root / "regular-file";
    writeText(notADir, "not a directory\n");
    std::filesystem::create_directories(scanDir / "bad,theme" / "cursors");
    std::filesystem::create_directories(scanDir / "has space" / "cursors");
    std::filesystem::create_directories(scanDir / "Valid-Cursor" / "cursors");

    const std::vector<CursorThemeInfo> scanned =
        discoverCursorThemesInDirs({root / "does-not-exist", notADir, scanDir});
    TEST_CHECK(scanned.size() == 1);
    TEST_CHECK(scanned[0].id == "Valid-Cursor");

    std::filesystem::remove_all(root);
  }

  void checkBuildHyprlandCursorBatchCommand() {
    TEST_CHECK(
        buildHyprlandCursorBatchCommand("Bibata-Modern-Ice", 24, true)
        == "keyword env XCURSOR_THEME,Bibata-Modern-Ice ; keyword env XCURSOR_SIZE,24 ; "
           "keyword env HYPRCURSOR_SIZE,24 ; keyword env HYPRCURSOR_THEME,Bibata-Modern-Ice ; "
           "setcursor Bibata-Modern-Ice 24"
    );

    TEST_CHECK(
        buildHyprlandCursorBatchCommand("Adwaita", 32, false)
        == "keyword env XCURSOR_THEME,Adwaita ; keyword env XCURSOR_SIZE,32 ; "
           "keyword env HYPRCURSOR_SIZE,32 ; keyword env HYPRCURSOR_THEME, ; "
           "setcursor Adwaita 32"
    );

    // Clamps out-of-range sizes to [12, 96]
    TEST_CHECK(buildHyprlandCursorBatchCommand("Adwaita", 4, false).contains("setcursor Adwaita 12"));
    TEST_CHECK(buildHyprlandCursorBatchCommand("Adwaita", 200, true).contains("setcursor Adwaita 96"));

    // Rejects invalid cursor theme IDs
    for (const std::string bad : {
             std::string(""),
             std::string("bad;theme"),
             std::string("bad,theme"),
             std::string("bad theme"),
             std::string("bad\ntheme"),
             std::string("bad\"theme"),
         }) {
      TEST_CHECK(buildHyprlandCursorBatchCommand(bad, 24, true).empty());
    }
  }

} // namespace

int main() {
  checkDiscoverCursorThemes();
  checkResolveEffectiveCursorTheme();
  checkWriteCursorThemeFilesPreservesIniAndClampsSize();
  checkCursorThemeIdValidationAndNonThrowingScan();
  checkBuildHyprlandCursorBatchCommand();
  return 0;
}
