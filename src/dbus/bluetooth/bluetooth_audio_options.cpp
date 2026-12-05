#include "dbus/bluetooth/bluetooth_audio_options.h"

#include "i18n/i18n.h"
#include "util/string_utils.h"

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>

namespace {

  std::string codecShortLabel(std::string_view codec) {
    if (codec == "aac") {
      return "AAC";
    }
    if (codec == "sbc") {
      return "SBC";
    }
    if (codec == "msbc") {
      return "mSBC";
    }
    if (codec == "cvsd") {
      return "CVSD";
    }
    return std::string(codec);
  }

  std::string profileLabel(std::string_view profile) {
    if (profile == "a2dp_sink") {
      return i18n::tr("control-center.bluetooth.audio-profile.a2dp");
    }
    if (profile == "hfp_hf") {
      return i18n::tr("control-center.bluetooth.audio-profile.hfp");
    }
    if (profile == "off") {
      return i18n::tr("control-center.bluetooth.audio-profile.off");
    }
    return std::string(profile);
  }

  std::string profileShortLabel(std::string_view profile) {
    if (profile == "a2dp_sink") {
      return i18n::tr("control-center.bluetooth.audio-profile-short.a2dp");
    }
    if (profile == "hfp_hf") {
      return i18n::tr("control-center.bluetooth.audio-profile-short.hfp");
    }
    if (profile == "off") {
      return i18n::tr("control-center.bluetooth.audio-profile.off");
    }
    return std::string(profile);
  }

  void appendA2dpCodecOptions(
      std::vector<BluetoothAudioCodecOption>& out, std::string_view codec, std::string_view activeCodec,
      std::string_view activeQuality
  ) {
    if (codec == "aac") {
      out.push_back({
          .codec = "aac",
          .quality = "high",
          .label = i18n::tr("control-center.bluetooth.audio-codec-option.aac-high"),
      });
      out.push_back({
          .codec = "aac",
          .quality = "medium",
          .label = i18n::tr("control-center.bluetooth.audio-codec-option.aac-balanced"),
      });
      if (activeCodec == "aac" && activeQuality == "low") {
        out.push_back({
            .codec = "aac",
            .quality = "low",
            .label = i18n::tr("control-center.bluetooth.audio-codec-option.aac-low"),
        });
      }
      return;
    }
    if (codec == "sbc") {
      out.push_back({
          .codec = "sbc",
          .quality = "high",
          .label = i18n::tr("control-center.bluetooth.audio-codec-option.sbc-high"),
      });
      out.push_back({
          .codec = "sbc",
          .quality = "medium",
          .label = i18n::tr("control-center.bluetooth.audio-codec-option.sbc-balanced"),
      });
      if (activeCodec == "sbc" && activeQuality == "low") {
        out.push_back({
            .codec = "sbc",
            .quality = "low",
            .label = i18n::tr("control-center.bluetooth.audio-codec-option.sbc-low"),
        });
      }
      return;
    }
  }

  std::string normalizeAudioMatchText(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    bool prevSpace = true;
    for (const char rawCh : text) {
      const auto ch = static_cast<unsigned char>(rawCh);
      if (ch == '"' || ch == '\'' || ch == '\\' || std::isspace(ch) != 0) {
        if (!prevSpace) {
          out.push_back(' ');
          prevSpace = true;
        }
        continue;
      }
      out.push_back(static_cast<char>(std::tolower(ch)));
      prevSpace = false;
    }
    if (!out.empty() && out.back() == ' ') {
      out.pop_back();
    }
    return out;
  }

  bool isBsdBluezVirtualNode(const AudioNode& node) {
    const std::string name = StringUtils::toLower(node.name);
    return name == "bsdbluez_headset" || name == "bsdbluez_headset_mic";
  }

} // namespace

std::vector<BluetoothAudioProfileOption> bluetoothAudioProfileOptions(const BluetoothDeviceInfo& device) {
  std::vector<BluetoothAudioProfileOption> options;
  options.reserve(device.availableAudioProfiles.size());
  for (const auto& profile : device.availableAudioProfiles) {
    if (profile.empty()) {
      continue;
    }
    options.push_back({
        .id = profile,
        .label = profileLabel(profile),
        .shortLabel = profileShortLabel(profile),
    });
  }
  return options;
}

std::optional<std::size_t>
activeAudioProfileIndex(const BluetoothDeviceInfo& device, std::span<const BluetoothAudioProfileOption> options) {
  for (std::size_t i = 0; i < options.size(); ++i) {
    if (options[i].id == device.activeAudioProfile) {
      return i;
    }
  }
  return std::nullopt;
}

std::vector<BluetoothAudioCodecOption> bluetoothAudioCodecOptions(const BluetoothDeviceInfo& device) {
  std::vector<BluetoothAudioCodecOption> options;
  if (device.activeAudioProfile == "off" || device.availableAudioCodecs.empty()) {
    return options;
  }

  const std::string effectiveQuality = !device.audioQuality.empty() ? device.audioQuality : std::string{"high"};

  for (const auto& codec : device.availableAudioCodecs) {
    if (codec.empty()) {
      continue;
    }
    if (codec == "aac" || codec == "sbc") {
      appendA2dpCodecOptions(options, codec, device.activeAudioCodec, device.audioQuality);
    } else if (codec == "msbc") {
      options.push_back({
          .codec = "msbc",
          .quality = effectiveQuality,
          .label = i18n::tr("control-center.bluetooth.audio-codec-option.msbc"),
      });
    } else if (codec == "cvsd") {
      options.push_back({
          .codec = "cvsd",
          .quality = effectiveQuality,
          .label = i18n::tr("control-center.bluetooth.audio-codec-option.cvsd"),
      });
    } else {
      options.push_back({
          .codec = codec,
          .quality = effectiveQuality,
          .label = codec,
      });
    }
  }
  return options;
}

std::optional<std::size_t>
activeAudioCodecIndex(const BluetoothDeviceInfo& device, std::span<const BluetoothAudioCodecOption> options) {
  if (device.activeAudioCodec.empty()) {
    return std::nullopt;
  }
  const std::string_view effectiveQuality =
      !device.audioQuality.empty() ? std::string_view(device.audioQuality) : std::string_view("high");
  for (std::size_t i = 0; i < options.size(); ++i) {
    if (options[i].codec == device.activeAudioCodec && options[i].quality == effectiveQuality) {
      return i;
    }
  }
  for (std::size_t i = 0; i < options.size(); ++i) {
    if (options[i].codec == device.activeAudioCodec) {
      return i;
    }
  }
  return std::nullopt;
}

std::string bluetoothAudioSummaryText(const BluetoothDeviceInfo& device) {
  if (!device.connected || device.availableAudioProfiles.empty()) {
    return {};
  }
  if (device.activeAudioProfile == "off") {
    return i18n::tr("control-center.bluetooth.audio-profile-short.off");
  }
  const std::string mode =
      !device.activeAudioProfile.empty() ? profileShortLabel(device.activeAudioProfile) : std::string{};
  const std::string codec = !device.activeAudioCodec.empty() ? codecShortLabel(device.activeAudioCodec) : std::string{};
  if (!mode.empty() && !codec.empty()) {
    return mode + " \u00b7 " + codec;
  }
  return !mode.empty() ? mode : codec;
}

const char* bluetoothAudioProfileGlyph(std::string_view profile) {
  if (profile == "hfp_hf") {
    return "headset";
  }
  if (profile == "off") {
    return "headphones-off";
  }
  return "headphones";
}

bool audioNodeMatchesBluetoothDevice(const AudioNode& node, const BluetoothDeviceInfo& device) {
  const std::string nodeName = StringUtils::toLower(node.name);
  const std::string nodeDesc = StringUtils::toLower(node.description);

  if (!device.address.empty()) {
    const std::string macColon = StringUtils::toLower(device.address);
    std::string macUnderscore = macColon;
    std::ranges::replace(macUnderscore, ':', '_');
    if (nodeName.contains(macColon)
        || nodeName.contains(macUnderscore)
        || nodeDesc.contains(macColon)
        || nodeDesc.contains(macUnderscore)) {
      return true;
    }
  }

  if (!device.audioDspDevice.empty()) {
    const std::string dspLower = StringUtils::toLower(device.audioDspDevice);
    const auto slash = dspLower.find_last_of('/');
    const std::string_view dspBase =
        slash != std::string::npos ? std::string_view(dspLower).substr(slash + 1) : std::string_view(dspLower);
    if (!dspBase.empty() && (nodeName.contains(dspBase) || nodeDesc.contains(dspBase))) {
      return true;
    }
  }

  if (!device.alias.empty() && device.alias != device.address) {
    const std::string normAlias = normalizeAudioMatchText(device.alias);
    if (!normAlias.empty()) {
      const std::string normDesc = normalizeAudioMatchText(node.description);
      const std::string normName = normalizeAudioMatchText(node.name);
      if (normDesc == normAlias || normDesc.contains(normAlias) || normName.contains(normAlias)) {
        return true;
      }
    }
  }

  return false;
}

const BluetoothDeviceInfo* findActiveBluetoothAudioDevice(
    std::span<const BluetoothDeviceInfo> devices, const AudioNode* defaultSink, const AudioNode* defaultSource
) {
  auto isAudioEligible = [](const BluetoothDeviceInfo& d) { return d.connected && !d.availableAudioProfiles.empty(); };
  auto isActiveAudio = [&](const BluetoothDeviceInfo& d) {
    return isAudioEligible(d) && d.activeAudioProfile != "off";
  };
  auto isActiveAudioWithDsp = [&](const BluetoothDeviceInfo& d) {
    return isActiveAudio(d) && !d.audioDspDevice.empty();
  };

  auto findMatchingNode = [&](const AudioNode* node, const auto& predicate) -> const BluetoothDeviceInfo* {
    if (node == nullptr) {
      return nullptr;
    }
    for (const auto& d : devices) {
      if (predicate(d) && audioNodeMatchesBluetoothDevice(*node, d)) {
        return &d;
      }
    }
    if (isBsdBluezVirtualNode(*node)) {
      for (const auto& d : devices) {
        if (predicate(d)) {
          return &d;
        }
      }
    }
    return nullptr;
  };

  auto findActiveForNode = [&](const AudioNode* node) -> const BluetoothDeviceInfo* {
    if (const auto* match = findMatchingNode(node, isActiveAudioWithDsp); match != nullptr) {
      return match;
    }
    return findMatchingNode(node, isActiveAudio);
  };

  if (const auto* match = findActiveForNode(defaultSink); match != nullptr) {
    return match;
  }
  if (const auto* match = findActiveForNode(defaultSource); match != nullptr) {
    return match;
  }
  if (const auto* match = findMatchingNode(defaultSink, isAudioEligible); match != nullptr) {
    return match;
  }
  if (const auto* match = findMatchingNode(defaultSource, isAudioEligible); match != nullptr) {
    return match;
  }

  for (const auto& d : devices) {
    if (isActiveAudioWithDsp(d)) {
      return &d;
    }
  }

  for (const auto& d : devices) {
    if (isActiveAudio(d)) {
      return &d;
    }
  }

  for (const auto& d : devices) {
    if (isAudioEligible(d)) {
      return &d;
    }
  }

  return nullptr;
}
