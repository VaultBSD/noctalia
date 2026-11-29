#pragma once

#include <chrono>
#include <optional>
#include <string>
#include <string_view>

namespace noctalia::tz {

  struct ZoneInfo {
    std::chrono::seconds offset{};
    bool isDst = false;
    std::string abbrev;
  };

  // True when `tzName` is empty (system-local zone) or names a valid IANA/system timezone.
  [[nodiscard]] bool isValidZone(std::string_view tzName);

  // Convert a UTC time_point to local civil seconds in `tzName` (or the system-local zone when empty).
  [[nodiscard]] std::optional<std::chrono::local_seconds>
  toLocal(std::chrono::system_clock::time_point tp, std::string_view tzName = {});

  // Convert local civil seconds in `tzName` (or the system-local zone when empty) to a UTC time_point.
  // When `lenient` is true, ambiguous/nonexistent DST wall times resolve via choose::earliest instead of failing.
  [[nodiscard]] std::optional<std::chrono::system_clock::time_point>
  toSystem(std::chrono::local_seconds local, bool lenient = false, std::string_view tzName = {});

  // Query UTC offset, DST flag, and abbreviation at `tp` in `tzName` (or system-local zone when empty).
  [[nodiscard]] std::optional<ZoneInfo> zoneInfo(std::chrono::sys_seconds tp, std::string_view tzName = {});

} // namespace noctalia::tz
