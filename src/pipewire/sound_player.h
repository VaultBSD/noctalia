#pragma once

#include "core/platform_backends.h"
#include "pipewire/pipewire_sound_output.h"
#include "pipewire/sound_buffer.h"
#include "platform/freebsd/freebsd_oss_sound_output.h"

#include <concepts>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace noctalia::platform {

  template <typename T>
  concept SoundOutputBackend =
      requires(T& mutOut, const std::string& name, const std::shared_ptr<const SoundBuffer>& buf, float vol) {
        { mutOut.play(name, buf, vol) } -> std::same_as<void>;
        { mutOut.setVolume(vol) } -> std::same_as<void>;
      };

} // namespace noctalia::platform

static_assert(noctalia::platform::SoundOutputBackend<NOCTALIA_SOUND_OUTPUT_IMPL>);

class SoundPlayer {
public:
  static constexpr std::string_view kEventVolumeChange = "audio-volume-change";
  static constexpr std::string_view kEventNotification = "message-new-instant";
  static constexpr std::string_view kEventPowerPlug = "power-plug";
  static constexpr std::string_view kEventPowerUnplug = "power-unplug";
  static constexpr std::string_view kEventScreenCapture = "screen-capture";

  SoundPlayer() = default;
  ~SoundPlayer() = default;

  static std::vector<std::pair<std::string, std::string>> availableThemes();

  SoundPlayer(const SoundPlayer&) = delete;
  SoundPlayer& operator=(const SoundPlayer&) = delete;

  void play(std::string_view name);
  void setTheme(std::string theme);
  void setShellSoundsEnabled(bool enabled);
  void setEventEnabled(std::string_view event, bool enabled);
  void setVolume(float volume);

  [[nodiscard]] std::optional<std::string>
  loadPluginSound(std::uint64_t ownerId, const std::string& name, const std::filesystem::path& path);
  void playPluginSound(std::uint64_t ownerId, const std::string& name);
  void unloadPluginSounds(std::uint64_t ownerId);

private:
  [[nodiscard]] static std::optional<std::string> decode(const std::filesystem::path& path, SoundBuffer& out);
  void loadThemeSounds();
  void playBuffer(const std::string& name, const std::shared_ptr<const SoundBuffer>& buffer);

  NOCTALIA_SOUND_OUTPUT_IMPL m_output;
  float m_volume = 1.0F;
  std::string m_theme;
  bool m_shellSoundsEnabled = true;
  std::set<std::string, std::less<>> m_disabledEvents;
  std::unordered_map<std::string, std::shared_ptr<const SoundBuffer>> m_buffers;
  std::unordered_map<std::uint64_t, std::unordered_map<std::string, std::shared_ptr<const SoundBuffer>>>
      m_pluginBuffers;
};
