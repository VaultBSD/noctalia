#pragma once

#include <cstdint>
#include <string>
#include <vector>

enum class BluetoothDeviceKind : std::uint8_t {
  Unknown,
  Headset,
  Headphones,
  Earbuds,
  Speaker,
  Microphone,
  Mouse,
  Keyboard,
  Phone,
  Computer,
  Gamepad,
  Watch,
  Tv,
};

struct BluetoothDeviceInfo {
  std::string path;
  std::string address;
  std::string alias;
  BluetoothDeviceKind kind = BluetoothDeviceKind::Unknown;
  bool paired = false;
  bool trusted = false;
  bool connected = false;
  bool connecting = false;
  bool hasRssi = false;
  std::int16_t rssi = 0;
  bool hasBattery = false;
  std::uint8_t batteryPercent = 0;
  // Set when batteryPercent came from UPower instead of BlueZ's Battery1.
  bool batteryFromUPower = false;
  // org.vaultbsd.bsdbluezd.Audio1 properties (FreeBSD bsdbluezd).
  std::vector<std::string> availableAudioProfiles;
  std::string activeAudioProfile;
  std::vector<std::string> availableAudioCodecs;
  std::string activeAudioCodec;
  std::string audioQuality;
  std::string audioDspDevice;
  std::uint32_t audioSampleRate = 0;
  std::uint8_t audioChannels = 0;

  bool operator==(const BluetoothDeviceInfo&) const = default;
};

struct BluetoothState {
  bool adapterPresent = false;
  bool powered = false;
  /// rfkill soft block (e.g. GDM/GNOME login screen) prevents powering on until cleared.
  bool rfkillSoftBlocked = false;
  bool discoverable = false;
  bool pairable = false;
  bool discovering = false;
  std::string adapterName;

  bool operator==(const BluetoothState&) const = default;
};

enum class BluetoothStateChangeOrigin : std::uint8_t {
  External,
  Noctalia,
};
