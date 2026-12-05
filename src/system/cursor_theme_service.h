#pragma once

#include "config/config_types.h"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

struct CursorThemeInfo {
  std::string id;
  std::string displayName;
  std::string comment;
  std::filesystem::path directory;
  bool hasXCursor = false;
  bool hasHyprcursor = false;

  bool operator==(const CursorThemeInfo&) const = default;
};

struct CursorApplyPaths {
  std::filesystem::path homeDir;
  std::filesystem::path xdgConfigHome;
};

// Returns the default search directories for cursor themes in precedence order.
std::vector<std::filesystem::path> defaultCursorSearchDirs();

// Discovers XCursor and Hyprcursor themes in the given directories (in precedence order),
// deduplicated by theme `id` and sorted naturally case-insensitively by `displayName`.
std::vector<CursorThemeInfo> discoverCursorThemesInDirs(const std::vector<std::filesystem::path>& searchDirs);

// Discovers cursor themes across `extraSearchDirs` (highest precedence) followed by
// `defaultCursorSearchDirs()`.
std::vector<CursorThemeInfo> discoverCursorThemes(const std::vector<std::filesystem::path>& extraSearchDirs = {});

// Resolves the cursor theme id for the current Light/Dark mode.
std::string resolveEffectiveCursorTheme(const CursorConfig& cfg, bool isLightMode);

// Validates that `themeId` is safe for INI config files and compositor IPC arguments.
bool isValidCursorThemeId(std::string_view themeId);

// Builds an atomic semicolon-separated `hyprctl --batch` command for setting env vars
// and applying the live cursor theme/size. Returns empty string if `themeId` is invalid.
std::string buildHyprlandCursorBatchCommand(std::string_view themeId, int size, bool hasHyprcursor);

// Atomically updates XCursor default index.theme, GTK 3/4 settings.ini, and KDE kcminputrc
// under `paths`, preserving unrelated INI sections and keys.
bool writeCursorThemeFiles(const std::string& themeId, int size, const CursorApplyPaths& paths);

// Resolves the effective cursor theme, updates config files under $HOME / $XDG_CONFIG_HOME,
// and applies the theme/size live via gsettings, hyprctl, or swaymsg when active.
bool applyCursorTheme(const CursorConfig& cfg, bool isLightMode, const std::vector<CursorThemeInfo>& themes);
