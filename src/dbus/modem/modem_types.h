#pragma once

#include <cstdint>
#include <string>

// MMModemState from the ModemManager D-Bus API (org.freedesktop.ModemManager1.Modem "State").
enum class CellularModemState : std::int8_t {
  Failed = -1,
  Unknown = 0,
  Initializing = 1,
  Locked = 2,
  Disabled = 3,
  Disabling = 4,
  Enabling = 5,
  Enabled = 6,
  Searching = 7,
  Registered = 8,
  Disconnecting = 9,
  Connecting = 10,
  Connected = 11,
};

struct CellularModemInfo {
  std::string path;         // ModemManager modem object path.
  std::string name;         // Manufacturer and model, e.g. "Quectel EG25-G"; may be empty.
  std::string operatorName; // Registered network operator; empty while unregistered.
  CellularModemState state = CellularModemState::Unknown;
  std::uint32_t accessTechnologies = 0; // MMModemAccessTechnology bitmask.
  std::uint8_t signalQuality = 0;       // 0..100

  bool operator==(const CellularModemInfo&) const = default;

  // Enabling counts as enabled so a toggle does not flicker off during the transition.
  bool enabled() const noexcept {
    return static_cast<std::int8_t>(state) >= static_cast<std::int8_t>(CellularModemState::Enabling);
  }
  bool connected() const noexcept { return state == CellularModemState::Connected; }
};

// Fastest generation present in an MMModemAccessTechnology bitmask ("5G", "LTE", ...).
// Technical names, intentionally not translated. Empty when nothing useful is reported.
const char* cellularAccessTechnologyName(std::uint32_t accessTechnologies) noexcept;

// Translated, human-readable form of a modem state ("Connected", "Searching…", ...).
std::string cellularStateText(CellularModemState state);
