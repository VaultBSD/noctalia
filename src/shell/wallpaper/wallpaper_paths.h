#pragma once

#include <cstdint>
#include <string>

struct WallpaperConfig;
struct WallpaperMonitorOverride;
struct WaylandOutput;
enum class ThemeMode : std::uint8_t;

namespace wallpaper {

  // Maps theme.mode=auto to the currently resolved light/dark appearance.
  ThemeMode effectiveThemeMode(ThemeMode mode, bool isLight) noexcept;

  const WallpaperMonitorOverride*
  findWallpaperMonitorOverride(const WallpaperConfig& config, const WaylandOutput& output);

  std::string resolveWallpaperDirectory(const WallpaperConfig& config, const WaylandOutput& output, ThemeMode mode);

  std::string resolveGlobalWallpaperDirectory(const WallpaperConfig& config, ThemeMode mode);

  // Resolves the configured Light/Dark wallpaper image (or `color:...`) for `output` (per-monitor override first,
  // then global `wallpaper_light`/`wallpaper_dark`). Returns empty if unset or `mode == ThemeMode::Auto`.
  std::string resolveThemeVariantWallpaper(const WallpaperConfig& config, const WaylandOutput* output, ThemeMode mode);

} // namespace wallpaper
