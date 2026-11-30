#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

std::string profileLabel(std::string_view profile);
std::string_view profileGlyphName(std::string_view profile);

/// Canonical low-power to high-power ordering of the well-known profiles.
std::span<const std::string_view> powerProfileOrder();

struct PowerProfilesState {
  std::string activeProfile;
  std::vector<std::string> profiles;
  std::string performanceInhibited;

  bool operator==(const PowerProfilesState&) const = default;
};

enum class PowerProfilesChangeOrigin : std::uint8_t {
  External,
  Noctalia,
};
