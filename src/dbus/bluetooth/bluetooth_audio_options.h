#pragma once

#include "dbus/bluetooth/bluetooth_types.h"
#include "pipewire/audio_types.h"

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

struct BluetoothAudioProfileOption {
  std::string id;
  std::string label;
  std::string shortLabel;
};

struct BluetoothAudioCodecOption {
  std::string codec;
  std::string quality;
  std::string label;
};

// Returns localized profile options ordered per device.availableAudioProfiles.
[[nodiscard]] std::vector<BluetoothAudioProfileOption> bluetoothAudioProfileOptions(const BluetoothDeviceInfo& device);

[[nodiscard]] std::optional<std::size_t>
activeAudioProfileIndex(const BluetoothDeviceInfo& device, std::span<const BluetoothAudioProfileOption> options);

// Returns localized codec options for the active profile; empty when profile is "off" or no codecs exist.
[[nodiscard]] std::vector<BluetoothAudioCodecOption> bluetoothAudioCodecOptions(const BluetoothDeviceInfo& device);

[[nodiscard]] std::optional<std::size_t>
activeAudioCodecIndex(const BluetoothDeviceInfo& device, std::span<const BluetoothAudioCodecOption> options);

// Short summary for connected devices with audio profiles, e.g. "Headphones · AAC" or "Audio Off".
[[nodiscard]] std::string bluetoothAudioSummaryText(const BluetoothDeviceInfo& device);

// Tabler glyph name for the active audio profile.
[[nodiscard]] const char* bluetoothAudioProfileGlyph(std::string_view profile);

// True when an AudioNode corresponds to the given Bluetooth device.
[[nodiscard]] bool audioNodeMatchesBluetoothDevice(const AudioNode& node, const BluetoothDeviceInfo& device);

// Selects the connected Bluetooth device exposing audio profiles that best matches the active output/input,
// falling back to the first connected Bluetooth audio device when none matches directly.
[[nodiscard]] const BluetoothDeviceInfo* findActiveBluetoothAudioDevice(
    std::span<const BluetoothDeviceInfo> devices, const AudioNode* defaultSink, const AudioNode* defaultSource
);
