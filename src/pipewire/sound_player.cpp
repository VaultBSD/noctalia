#include "pipewire/sound_player.h"

#include "core/log.h"
#include "system/freedesktop_key_file.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <map>
#include <ranges>
#include <set>
#include <sndfile.h>
#include <string_view>

namespace {

  constexpr Logger kLog("sound");

  namespace fs = std::filesystem;
  constexpr std::array<std::string_view, 4> kExtensions = {".disabled", ".oga", ".ogg", ".wav"};

  std::vector<std::string> splitList(std::string_view value) {
    std::vector<std::string> result;
    // Spec says "All lists are comma-separated", but its own example and
    // COSMIC's sound theme use space
    for (auto part1 : value | std::views::split(' ')) {
      for (auto part2 : std::string_view(part1) | std::views::split(',')) {
        std::string_view token(part2);
        if (!token.empty()) {
          result.emplace_back(token);
        }
      }
    }
    return result;
  }

  std::vector<fs::path> soundBaseDirs() {
    std::vector<fs::path> dataDirs;
    if (const char* dataHome = std::getenv("XDG_DATA_HOME"); dataHome != nullptr && *dataHome != '\0') {
      dataDirs.emplace_back(fs::path(dataHome) / "sounds");
    } else if (const char* userHome = std::getenv("HOME"); userHome != nullptr && *userHome != '\0') {
      dataDirs.emplace_back(fs::path(userHome) / ".local/share/sounds");
    }
    if (const char* dataDirsEnv = std::getenv("XDG_DATA_DIRS"); dataDirsEnv != nullptr && *dataDirsEnv != '\0') {
      for (const auto directory : std::string_view(dataDirsEnv) | std::views::split(':')) {
        std::string_view piece(directory);
        if (!piece.empty()) {
          dataDirs.emplace_back(fs::path(piece) / "sounds");
        }
      }
    } else {
      dataDirs.emplace_back("/usr/local/share/sounds");
      dataDirs.emplace_back("/usr/share/sounds");
    }
    return dataDirs;
  }

  enum class ThemeSoundLookupState {
    NotFound,
    Found,
    Disabled,
  };

  struct ThemeSoundLookupResult {
    ThemeSoundLookupState state = ThemeSoundLookupState::NotFound;
    fs::path path;
  };

  ThemeSoundLookupResult
  findThemeSoundInTree(std::string_view event, std::string_view theme, std::set<std::string>& visited) {
    if (!visited.insert(std::string(theme)).second) {
      // Prevent infinite recursion when themes inherit cyclically.
      return {};
    }

    std::vector<std::string> parents;
    const auto baseDirs = soundBaseDirs();

    // Find index.theme.
    std::optional<freedesktop::ParseResult> parsed;
    for (const auto& baseDir : baseDirs) {
      const fs::path root = baseDir / theme;
      const fs::path indexPath = root / "index.theme";
      if (!fs::is_regular_file(indexPath)) {
        continue;
      }
      const auto parsedFile = freedesktop::parseKeyFile(indexPath);
      if (!parsedFile) {
        return {};
      }
      parsed = *parsedFile;
      break;
    }
    if (!parsed.has_value()) {
      return {};
    }

    // Find sounds, stripping trailing dash components from the event name until one matches.
    std::vector<std::string> directories{"stereo"};
    if (const auto listed = parsed->file.value("Sound Theme", "Directories"); listed.has_value()) {
      directories = splitList(*listed);
    }
    for (std::string_view name = event; !name.empty();) {
      for (const auto& baseDir : baseDirs) {
        const fs::path root = baseDir / theme;
        if (!fs::is_directory(root)) {
          continue;
        }
        for (const auto& directory : directories) {
          if (parsed->file.value(directory, "OutputProfile").value_or("stereo") != "stereo") {
            continue;
          }
          for (const auto extension : kExtensions) {
            const fs::path path = root / directory / (std::string(name) + std::string(extension));
            if (!fs::is_regular_file(path)) {
              continue;
            }
            if (extension == ".disabled") {
              return {.state = ThemeSoundLookupState::Disabled};
            }
            return {.state = ThemeSoundLookupState::Found, .path = path};
          }
        }
      }
      const auto dash = name.rfind('-');
      name = dash == std::string_view::npos ? std::string_view{} : name.substr(0, dash);
    }

    if (const auto inherits = parsed->file.value("Sound Theme", "Inherits"); inherits.has_value()) {
      parents = splitList(*inherits);
    }
    for (const auto& parent : parents) {
      auto result = findThemeSoundInTree(event, parent, visited);
      if (result.state != ThemeSoundLookupState::NotFound) {
        return result;
      }
    }
    return {};
  }

  ThemeSoundLookupResult findThemeSound(std::string_view event, std::string_view theme) {
    std::set<std::string> visited;
    auto result = findThemeSoundInTree(event, theme, visited);
    if (result.state == ThemeSoundLookupState::NotFound && theme != "freedesktop") {
      result = findThemeSoundInTree(event, "freedesktop", visited);
    }
    return result;
  }

} // namespace

std::vector<std::pair<std::string, std::string>> SoundPlayer::availableThemes() {
  std::map<std::string, std::string> themes;
  for (const auto& baseDir : soundBaseDirs()) {
    std::error_code error;
    for (const auto& entry : fs::directory_iterator(baseDir, error)) {
      if (error or !entry.is_directory(error)) {
        continue;
      }
      const auto parsed = freedesktop::parseKeyFile(entry.path() / "index.theme");
      if (!parsed) {
        continue;
      }
      if (parsed->file.value("Sound Theme", "Hidden").value_or("false") == "true") {
        continue;
      }
      themes.emplace(
          entry.path().filename().string(),
          std::string(parsed->file.value("Sound Theme", "Name").value_or(entry.path().filename().string()))
      );
    }
  }
  return {themes.begin(), themes.end()};
}

void SoundPlayer::setTheme(std::string theme) {
  if (theme == m_theme) {
    return;
  }

  m_theme = std::move(theme);
  loadThemeSounds();
}

void SoundPlayer::loadThemeSounds() {
  m_buffers.clear();
  if (!m_shellSoundsEnabled || m_theme.empty()) {
    return;
  }

  for (const std::string_view event :
       {kEventNotification, kEventVolumeChange, kEventPowerPlug, kEventPowerUnplug, kEventScreenCapture}) {
    const auto result = findThemeSound(event, m_theme);
    if (result.state == ThemeSoundLookupState::Disabled) {
      kLog.info("sound theme '{}': event '{}' is disabled", m_theme, event);
      continue;
    }
    if (result.state == ThemeSoundLookupState::NotFound) {
      kLog.error("sound theme '{}' is missing sound '{}'", m_theme, event);
      continue;
    }

    SoundBuffer buffer;
    if (const auto error = decode(result.path, buffer)) {
      kLog.warn("failed to load sound \"{}\" from {}: {}", event, result.path.string(), *error);
      continue;
    }
    m_buffers[std::string(event)] = std::make_shared<const SoundBuffer>(std::move(buffer));
    kLog.info("sound theme '{}': loaded {} for event '{}'", m_theme, result.path.c_str(), event);
  }
}

std::optional<std::string> SoundPlayer::decode(const fs::path& path, SoundBuffer& out) {
  SF_INFO info{};
  SNDFILE* file = sf_open(path.string().c_str(), SFM_READ, &info);
  if (file == nullptr) {
    return "failed to open audio file: " + std::string(sf_strerror(nullptr));
  }

  if (info.frames <= 0 || info.channels <= 0 || info.samplerate <= 0) {
    sf_close(file);
    return "audio file has no samples";
  }

  out.sampleRate = static_cast<std::uint32_t>(info.samplerate);
  out.channels = static_cast<std::uint32_t>(info.channels);
  out.samples.resize(static_cast<std::size_t>(info.frames) * out.channels);

  const sf_count_t readFrames = sf_readf_float(file, out.samples.data(), info.frames);
  sf_close(file);
  if (readFrames <= 0) {
    return "audio file has no samples";
  }

  out.samples.resize(static_cast<std::size_t>(readFrames) * out.channels);
  return std::nullopt;
}

std::optional<std::string>
SoundPlayer::loadPluginSound(std::uint64_t ownerId, const std::string& name, const fs::path& path) {
  SoundBuffer buffer;
  if (const auto error = decode(path, buffer)) {
    kLog.warn("failed to load plugin sound \"{}\" from {}: {}", name, path.string(), *error);
    return error;
  }

  m_pluginBuffers[ownerId][name] = std::make_shared<const SoundBuffer>(std::move(buffer));
  kLog.info("loaded plugin sound \"{}\" from {}", name, path.string());
  return std::nullopt;
}

void SoundPlayer::unloadPluginSounds(std::uint64_t ownerId) { m_pluginBuffers.erase(ownerId); }

void SoundPlayer::play(std::string_view name) {
  if (!m_shellSoundsEnabled || m_disabledEvents.contains(name)) {
    return;
  }
  const auto it = m_buffers.find(std::string(name));
  if (it == m_buffers.end()) {
    return;
  }
  playBuffer(std::string(name), it->second);
}

void SoundPlayer::playPluginSound(std::uint64_t ownerId, const std::string& name) {
  const auto ownerIt = m_pluginBuffers.find(ownerId);
  if (ownerIt == m_pluginBuffers.end()) {
    kLog.warn("plugin sound \"{}\" is not loaded", name);
    return;
  }

  const auto soundIt = ownerIt->second.find(name);
  if (soundIt == ownerIt->second.end()) {
    kLog.warn("plugin sound \"{}\" is not loaded", name);
    return;
  }
  playBuffer(name, soundIt->second);
}

void SoundPlayer::playBuffer(const std::string& name, const std::shared_ptr<const SoundBuffer>& buffer) {
  if (m_volume <= 0.0F || buffer == nullptr || buffer->samples.empty()) {
    return;
  }
  m_output.play(name, buffer, m_volume);
}

void SoundPlayer::setShellSoundsEnabled(bool enabled) {
  if (m_shellSoundsEnabled == enabled) {
    return;
  }
  m_shellSoundsEnabled = enabled;
  loadThemeSounds();
}

void SoundPlayer::setEventEnabled(std::string_view event, bool enabled) {
  if (enabled) {
    m_disabledEvents.erase(std::string(event));
  } else {
    m_disabledEvents.insert(std::string(event));
  }
}

void SoundPlayer::setVolume(float volume) {
  m_volume = std::clamp(volume, 0.0F, 1.0F);
  m_output.setVolume(m_volume);
}
