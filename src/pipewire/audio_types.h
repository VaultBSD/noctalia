#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct AudioNode {
  std::uint32_t id = 0;
  std::string name;
  std::string description;
  std::string applicationName;
  std::string applicationId;
  std::string applicationBinary;
  std::string streamTitle;
  std::string iconName;
  std::string mediaClass; // "Audio/Sink", "Audio/Source"
  // Explicit output route of a program stream (metadata "target.object"): routePinned is set while
  // the stream does not follow the default sink; routeSinkId is the resolved sink node id, or 0 when
  // the pinned target no longer exists.
  bool routePinned = false;
  std::uint32_t routeSinkId = 0;
  float volume = 1.0F;
  bool muted = false;
  std::uint32_t channelCount = 0;
  bool isDefault = false;
  bool available = true; // false for a device whose active route is unavailable (e.g. unplugged HDMI)

  bool operator==(const AudioNode&) const = default;
};

// User-facing label for a sink/source: human-readable device description, falling back to node name.
[[nodiscard]] inline std::string audioDeviceLabel(const AudioNode& node) {
  return !node.description.empty() ? node.description : node.name;
}

struct AudioState {
  std::vector<AudioNode> sinks;
  std::vector<AudioNode> sources;
  std::vector<AudioNode> programOutputs; // "Stream/Output/Audio" (application playback streams)
  std::uint32_t defaultSinkId = 0;
  std::uint32_t defaultSourceId = 0;

  bool operator==(const AudioState&) const = default;
};

enum class PrivacyCaptureKind : std::uint8_t {
  Microphone,
  Camera,
  Screen,
};

struct PrivacyCapture {
  PrivacyCaptureKind kind = PrivacyCaptureKind::Microphone;
  std::uint32_t nodeId = 0;
  std::string appName;

  bool operator==(const PrivacyCapture&) const = default;
};

struct PrivacyState {
  std::vector<PrivacyCapture> captures;

  bool operator==(const PrivacyState&) const = default;
};
