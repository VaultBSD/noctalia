#include "system/cursor_theme_service.h"

#include "compositors/compositor_detect.h"
#include "config/atomic_file.h"
#include "core/log.h"
#include "system/freedesktop_key_file.h"
#include "system/process.h"
#include "util/file_utils.h"
#include "util/string_utils.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

  constexpr Logger kLog("cursor");
  constexpr int kMinCursorSize = 12;
  constexpr int kMaxCursorSize = 96;

  void appendColonSeparatedDirs(
      const char* envValue, bool appendIconsSubdir, std::vector<std::filesystem::path>& out,
      std::unordered_set<std::string>& seen
  ) {
    if (envValue == nullptr || *envValue == '\0') {
      return;
    }
    const std::string_view raw(envValue);
    std::size_t start = 0;
    while (start <= raw.size()) {
      const std::size_t colon = raw.find(':', start);
      const std::string_view part =
          colon == std::string_view::npos ? raw.substr(start) : raw.substr(start, colon - start);
      if (!part.empty()) {
        std::filesystem::path dir = FileUtils::expandUserPath(std::string(part));
        if (appendIconsSubdir) {
          dir /= "icons";
        }
        const std::string normalized = dir.lexically_normal().string();
        if (seen.insert(normalized).second) {
          out.push_back(std::move(dir));
        }
      }
      if (colon == std::string_view::npos) {
        break;
      }
      start = colon + 1;
    }
  }

  void appendUniqueDir(
      std::filesystem::path dir, std::vector<std::filesystem::path>& out, std::unordered_set<std::string>& seen
  ) {
    if (dir.empty()) {
      return;
    }
    const std::string normalized = dir.lexically_normal().string();
    if (seen.insert(normalized).second) {
      out.push_back(std::move(dir));
    }
  }

  std::string stripQuotes(std::string_view text) {
    std::string trimmed = StringUtils::trim(text);
    if (trimmed.size() >= 2
        && ((trimmed.front() == '"' && trimmed.back() == '"') || (trimmed.front() == '\'' && trimmed.back() == '\''))) {
      return trimmed.substr(1, trimmed.size() - 2);
    }
    return trimmed;
  }

  void parseHyprcursorManifest(const std::filesystem::path& manifestPath, std::string& nameOut, std::string& descOut) {
    std::ifstream in(manifestPath);
    if (!in.is_open()) {
      return;
    }
    std::string line;
    while (std::getline(in, line)) {
      if (!line.empty() && line.back() == '\r') {
        line.pop_back();
      }
      const std::string trimmed = StringUtils::trim(line);
      if (trimmed.empty() || trimmed.front() == '#') {
        continue;
      }
      const std::size_t eq = trimmed.find('=');
      if (eq == std::string::npos) {
        continue;
      }
      const std::string key = StringUtils::toLower(StringUtils::trim(std::string_view(trimmed).substr(0, eq)));
      const std::string val = stripQuotes(std::string_view(trimmed).substr(eq + 1));
      if (key == "name" && nameOut.empty()) {
        nameOut = val;
      } else if (key == "description" && descOut.empty()) {
        descOut = val;
      }
    }
  }

  bool upsertIniSectionKeys(
      const std::filesystem::path& path, std::string_view targetSection,
      const std::vector<std::pair<std::string, std::string>>& updates
  ) {
    if (path.empty() || updates.empty()) {
      return false;
    }

    std::vector<std::string> lines;
    std::error_code ec;
    if (std::filesystem::exists(path, ec)) {
      std::ifstream in(path);
      if (!in.is_open()) {
        kLog.warn("failed to open {} for reading", path.string());
        return false;
      }
      std::string line;
      while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') {
          line.pop_back();
        }
        lines.push_back(std::move(line));
      }
    }

    std::vector<bool> updated(updates.size(), false);
    std::optional<std::size_t> sectionStart;
    std::optional<std::size_t> sectionEnd;

    for (std::size_t i = 0; i < lines.size(); ++i) {
      const std::string trimmed = StringUtils::trim(lines[i]);
      if (trimmed.empty() || trimmed.front() == '#' || trimmed.front() == ';') {
        continue;
      }
      if (trimmed.front() == '[' && trimmed.back() == ']') {
        const std::string_view sectionName = std::string_view(trimmed).substr(1, trimmed.size() - 2);
        if (sectionStart.has_value() && !sectionEnd.has_value()) {
          sectionEnd = i;
        }
        if (!sectionStart.has_value() && sectionName == targetSection) {
          sectionStart = i;
        }
        continue;
      }

      if (sectionStart.has_value() && !sectionEnd.has_value()) {
        const std::size_t eq = trimmed.find('=');
        if (eq != std::string::npos) {
          const std::string key = StringUtils::trim(std::string_view(trimmed).substr(0, eq));
          for (std::size_t k = 0; k < updates.size(); ++k) {
            if (key == updates[k].first) {
              lines[i] = updates[k].first + "=" + updates[k].second;
              updated[k] = true;
              break;
            }
          }
        }
      }
    }

    if (sectionStart.has_value() && !sectionEnd.has_value()) {
      sectionEnd = lines.size();
    }

    std::vector<std::string> missingLines;
    for (std::size_t k = 0; k < updates.size(); ++k) {
      if (!updated[k]) {
        missingLines.push_back(updates[k].first + "=" + updates[k].second);
      }
    }

    if (!missingLines.empty()) {
      if (sectionStart.has_value()) {
        std::size_t insertPos = *sectionEnd;
        while (insertPos > *sectionStart + 1 && StringUtils::trim(lines[insertPos - 1]).empty()) {
          --insertPos;
        }
        lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(insertPos), missingLines.begin(), missingLines.end());
      } else {
        while (!lines.empty() && StringUtils::trim(lines.back()).empty()) {
          lines.pop_back();
        }
        if (!lines.empty()) {
          lines.emplace_back();
        }
        lines.push_back("[" + std::string(targetSection) + "]");
        lines.insert(lines.end(), missingLines.begin(), missingLines.end());
      }
    }

    std::string out;
    for (const auto& l : lines) {
      out += l;
      out.push_back('\n');
    }

    if (!writeTextFileAtomic(path, out)) {
      kLog.warn("failed to write {}", path.string());
      return false;
    }
    return true;
  }

  CursorApplyPaths resolveDefaultApplyPaths() {
    CursorApplyPaths paths;
    if (const char* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
      paths.homeDir = std::filesystem::path(home);
    }
    if (const char* xdgConfig = std::getenv("XDG_CONFIG_HOME"); xdgConfig != nullptr && *xdgConfig != '\0') {
      paths.xdgConfigHome = FileUtils::expandUserPath(xdgConfig);
    } else if (!paths.homeDir.empty()) {
      paths.xdgConfigHome = paths.homeDir / ".config";
    }
    return paths;
  }

} // namespace

std::vector<std::filesystem::path> defaultCursorSearchDirs() {
  std::vector<std::filesystem::path> dirs;
  std::unordered_set<std::string> seen;

  appendColonSeparatedDirs(std::getenv("XCURSOR_PATH"), /*appendIconsSubdir=*/false, dirs, seen);

  const char* home = std::getenv("HOME");
  if (home != nullptr && *home != '\0') {
    appendUniqueDir(std::filesystem::path(home) / ".icons", dirs, seen);
  }

  if (const char* xdgDataHome = std::getenv("XDG_DATA_HOME"); xdgDataHome != nullptr && *xdgDataHome != '\0') {
    appendUniqueDir(FileUtils::expandUserPath(xdgDataHome) / "icons", dirs, seen);
  } else if (home != nullptr && *home != '\0') {
    appendUniqueDir(std::filesystem::path(home) / ".local" / "share" / "icons", dirs, seen);
  }

  if (const char* xdgDataDirs = std::getenv("XDG_DATA_DIRS"); xdgDataDirs != nullptr && *xdgDataDirs != '\0') {
    appendColonSeparatedDirs(xdgDataDirs, /*appendIconsSubdir=*/true, dirs, seen);
  } else {
    appendUniqueDir("/usr/local/share/icons", dirs, seen);
    appendUniqueDir("/usr/share/icons", dirs, seen);
  }

  appendUniqueDir("/usr/local/share/icons", dirs, seen);
  appendUniqueDir("/usr/share/icons", dirs, seen);
  return dirs;
}

std::vector<CursorThemeInfo> discoverCursorThemesInDirs(const std::vector<std::filesystem::path>& searchDirs) {
  std::vector<CursorThemeInfo> result;
  std::unordered_set<std::string> seenIds;

  for (const auto& searchDir : searchDirs) {
    if (searchDir.empty()) {
      continue;
    }
    std::error_code ec;
    if (!std::filesystem::exists(searchDir, ec) || !std::filesystem::is_directory(searchDir, ec)) {
      continue;
    }

    std::filesystem::directory_iterator it(searchDir, std::filesystem::directory_options::skip_permission_denied, ec);
    const std::filesystem::directory_iterator end;
    for (; !ec && it != end; it.increment(ec)) {
      const auto& entry = *it;
      std::error_code typeEc;
      if (!entry.is_directory(typeEc) || typeEc) {
        continue;
      }

      const std::string id = entry.path().filename().string();
      if (id == "default" || !isValidCursorThemeId(id) || seenIds.contains(id)) {
        continue;
      }

      const bool hasXCursor = std::filesystem::is_directory(entry.path() / "cursors", typeEc) && !typeEc;
      typeEc.clear();
      const bool hasHyprcursor = std::filesystem::is_directory(entry.path() / "hyprcursors", typeEc)
          && !typeEc
          && std::filesystem::is_regular_file(entry.path() / "manifest.hl", typeEc)
          && !typeEc;

      if (!hasXCursor && !hasHyprcursor) {
        continue;
      }

      seenIds.insert(id);

      CursorThemeInfo info;
      info.id = id;
      info.directory = entry.path();
      info.hasXCursor = hasXCursor;
      info.hasHyprcursor = hasHyprcursor;

      const std::filesystem::path indexTheme = entry.path() / "index.theme";
      if (auto parsed = freedesktop::parseKeyFile(indexTheme); parsed.has_value()) {
        if (auto name = parsed->file.value("Icon Theme", "Name")) {
          info.displayName = StringUtils::trim(freedesktop::unescapeValue(*name));
        }
        if (auto comment = parsed->file.value("Icon Theme", "Comment")) {
          info.comment = StringUtils::trim(freedesktop::unescapeValue(*comment));
        }
      }

      if (info.displayName.empty() || info.comment.empty()) {
        const std::filesystem::path manifest = entry.path() / "manifest.hl";
        std::error_code manEc;
        if (std::filesystem::is_regular_file(manifest, manEc) && !manEc) {
          parseHyprcursorManifest(manifest, info.displayName, info.comment);
        }
      }

      if (info.displayName.empty()) {
        info.displayName = id;
      }

      result.push_back(std::move(info));
    }
  }

  std::ranges::sort(result, [](const CursorThemeInfo& a, const CursorThemeInfo& b) {
    if (StringUtils::naturalCaseInsensitiveLess(a.displayName, b.displayName)) {
      return true;
    }
    if (StringUtils::naturalCaseInsensitiveLess(b.displayName, a.displayName)) {
      return false;
    }
    return StringUtils::naturalCaseInsensitiveLess(a.id, b.id);
  });

  return result;
}

std::vector<CursorThemeInfo> discoverCursorThemes(const std::vector<std::filesystem::path>& extraSearchDirs) {
  if (extraSearchDirs.empty()) {
    return discoverCursorThemesInDirs(defaultCursorSearchDirs());
  }
  std::vector<std::filesystem::path> combined = extraSearchDirs;
  for (auto& dir : defaultCursorSearchDirs()) {
    combined.push_back(std::move(dir));
  }
  return discoverCursorThemesInDirs(combined);
}

std::string resolveEffectiveCursorTheme(const CursorConfig& cfg, bool isLightMode) {
  if (cfg.themeAware) {
    const std::string& variant = isLightMode ? cfg.lightTheme : cfg.darkTheme;
    if (!variant.empty()) {
      return variant;
    }
  }
  return cfg.theme;
}

bool isValidCursorThemeId(std::string_view themeId) {
  if (themeId.empty() || themeId == "." || themeId == "..") {
    return false;
  }
  for (const char ch : themeId) {
    const auto uch = static_cast<unsigned char>(ch);
    if (uch < 0x20U || uch == 0x7FU || std::isspace(uch) != 0) {
      return false;
    }
    switch (ch) {
    case ',':
    case ';':
    case '[':
    case ']':
    case '=':
    case '"':
    case '\'':
    case '\\':
    case '/':
      return false;
    default:
      break;
    }
  }
  return true;
}

std::string buildHyprlandCursorBatchCommand(std::string_view themeId, int size, bool hasHyprcursor) {
  if (!isValidCursorThemeId(themeId)) {
    return {};
  }
  const int clampedSize = std::clamp(size, kMinCursorSize, kMaxCursorSize);
  const std::string sizeStr = std::to_string(clampedSize);
  const std::string theme(themeId);

  std::string cmd;
  cmd.reserve(160 + theme.size() * 3);
  cmd += "keyword env XCURSOR_THEME,";
  cmd += theme;
  cmd += " ; keyword env XCURSOR_SIZE,";
  cmd += sizeStr;
  cmd += " ; keyword env HYPRCURSOR_SIZE,";
  cmd += sizeStr;
  cmd += " ; keyword env HYPRCURSOR_THEME,";
  if (hasHyprcursor) {
    cmd += theme;
  }
  cmd += " ; setcursor ";
  cmd += theme;
  cmd += ' ';
  cmd += sizeStr;
  return cmd;
}

bool writeCursorThemeFiles(const std::string& themeId, int size, const CursorApplyPaths& paths) {
  if (!isValidCursorThemeId(themeId)) {
    if (!themeId.empty()) {
      kLog.warn("refusing to write invalid cursor theme id '{}'", themeId);
    }
    return false;
  }
  const int clampedSize = std::clamp(size, kMinCursorSize, kMaxCursorSize);
  const std::string sizeStr = std::to_string(clampedSize);

  bool anyWritten = false;
  bool allOk = true;

  if (!paths.homeDir.empty()) {
    const bool ok = upsertIniSectionKeys(
        paths.homeDir / ".icons" / "default" / "index.theme", "Icon Theme", {{"Inherits", themeId}, {"Size", sizeStr}}
    );
    anyWritten = anyWritten || ok;
    allOk = allOk && ok;
  }

  if (!paths.xdgConfigHome.empty()) {
    const bool okGtk3 = upsertIniSectionKeys(
        paths.xdgConfigHome / "gtk-3.0" / "settings.ini", "Settings",
        {{"gtk-cursor-theme-name", themeId}, {"gtk-cursor-theme-size", sizeStr}}
    );
    const bool okGtk4 = upsertIniSectionKeys(
        paths.xdgConfigHome / "gtk-4.0" / "settings.ini", "Settings",
        {{"gtk-cursor-theme-name", themeId}, {"gtk-cursor-theme-size", sizeStr}}
    );
    const bool okKde = upsertIniSectionKeys(
        paths.xdgConfigHome / "kcminputrc", "Mouse", {{"cursorTheme", themeId}, {"cursorSize", sizeStr}}
    );
    anyWritten = anyWritten || okGtk3 || okGtk4 || okKde;
    allOk = allOk && okGtk3 && okGtk4 && okKde;
  }

  return anyWritten && allOk;
}

bool applyCursorTheme(const CursorConfig& cfg, bool isLightMode, const std::vector<CursorThemeInfo>& themes) {
  const std::string themeId = resolveEffectiveCursorTheme(cfg, isLightMode);
  if (!isValidCursorThemeId(themeId)) {
    if (!themeId.empty()) {
      kLog.warn("refusing to apply invalid cursor theme id '{}'", themeId);
    }
    return false;
  }

  const int size = std::clamp(cfg.size, kMinCursorSize, kMaxCursorSize);
  const std::string sizeStr = std::to_string(size);

  const bool filesOk = writeCursorThemeFiles(themeId, size, resolveDefaultApplyPaths());

  if (process::commandExists("gsettings")) {
    (void)process::runAsync({"gsettings", "set", "org.gnome.desktop.interface", "cursor-theme", themeId});
    (void)process::runAsync({"gsettings", "set", "org.gnome.desktop.interface", "cursor-size", sizeStr});
  }

  if (compositors::isHyprland()) {
    bool hasHyprcursor = false;
    for (const auto& t : themes) {
      if (t.id == themeId) {
        hasHyprcursor = t.hasHyprcursor;
        break;
      }
    }
    if (const std::string batchCmd = buildHyprlandCursorBatchCommand(themeId, size, hasHyprcursor); !batchCmd.empty()) {
      (void)process::runAsync({"hyprctl", "--batch", batchCmd});
    }
  }

  if (compositors::isSway()) {
    (void)process::runAsync({"swaymsg", "seat", "seat0", "xcursor_theme", themeId, sizeStr});
  }

  kLog.info("applied cursor theme '{}' (size {})", themeId, size);
  return filesOk;
}
