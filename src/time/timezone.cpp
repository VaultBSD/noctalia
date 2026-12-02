#include "time/timezone.h"

#include <algorithm>
#include <cstdint>
#include <exception>
#include <string>

#if defined(__FreeBSD__)                                                                                               \
    || (defined(_LIBCPP_VERSION) && (!defined(_LIBCPP_HAS_TIME_ZONE_DATABASE) || !_LIBCPP_HAS_TIME_ZONE_DATABASE))
#define NOCTALIA_USE_GLIB_TZDB 1
#include <glib.h>
#else
#define NOCTALIA_USE_GLIB_TZDB 0
#endif

namespace noctalia::tz {

#if !NOCTALIA_USE_GLIB_TZDB

  namespace {

    const std::chrono::time_zone* resolveZone(std::string_view tzName) {
      if (tzName.empty()) {
        return std::chrono::current_zone();
      }
      return std::chrono::locate_zone(tzName);
    }

  } // namespace

  bool isValidZone(std::string_view tzName) {
    if (tzName.empty()) {
      return true;
    }
    try {
      return std::chrono::locate_zone(tzName) != nullptr;
    } catch (...) {
      return false;
    }
  }

  std::optional<std::chrono::local_seconds> toLocal(std::chrono::system_clock::time_point tp, std::string_view tzName) {
    try {
      const auto* tz = resolveZone(tzName);
      if (tz == nullptr) {
        return std::nullopt;
      }
      return std::chrono::floor<std::chrono::seconds>(tz->to_local(tp));
    } catch (const std::exception&) {
      return std::nullopt;
    }
  }

  std::optional<std::chrono::system_clock::time_point>
  toSystem(std::chrono::local_seconds local, bool lenient, std::string_view tzName) {
    try {
      const auto* tz = resolveZone(tzName);
      if (tz == nullptr) {
        return std::nullopt;
      }
      if (lenient) {
        return std::chrono::time_point_cast<std::chrono::system_clock::duration>(
            tz->to_sys(local, std::chrono::choose::earliest)
        );
      }
      return std::chrono::time_point_cast<std::chrono::system_clock::duration>(
          std::chrono::time_point_cast<std::chrono::seconds>(tz->to_sys(local))
      );
    } catch (const std::exception&) {
      return std::nullopt;
    }
  }

  std::optional<ZoneInfo> zoneInfo(std::chrono::sys_seconds tp, std::string_view tzName) {
    try {
      const auto* tz = resolveZone(tzName);
      if (tz == nullptr) {
        return std::nullopt;
      }
      const auto info = tz->get_info(tp);
      return ZoneInfo{
          .offset = info.offset,
          .isDst = info.save != std::chrono::minutes::zero(),
          .abbrev = info.abbrev,
      };
    } catch (const std::exception&) {
      return std::nullopt;
    }
  }

#else

  namespace {

    struct GTimeZoneGuard {
      GTimeZone* tz = nullptr;

      explicit GTimeZoneGuard(std::string_view tzName) {
        if (tzName.empty()) {
          tz = g_time_zone_new_local();
        } else {
          const std::string owned(tzName);
          tz = g_time_zone_new_identifier(owned.c_str());
        }
      }

      ~GTimeZoneGuard() {
        if (tz != nullptr) {
          g_time_zone_unref(tz);
        }
      }

      GTimeZoneGuard(const GTimeZoneGuard&) = delete;
      GTimeZoneGuard& operator=(const GTimeZoneGuard&) = delete;
    };

    std::int64_t offsetAtUniversal(GTimeZone* tz, std::int64_t utcSec) {
      const gint iv = g_time_zone_find_interval(tz, G_TIME_TYPE_UNIVERSAL, utcSec);
      if (iv < 0) {
        return 0;
      }
      return static_cast<std::int64_t>(g_time_zone_get_offset(tz, iv));
    }

  } // namespace

  bool isValidZone(std::string_view tzName) {
    if (tzName.empty()) {
      return true;
    }
    GTimeZoneGuard guard(tzName);
    return guard.tz != nullptr;
  }

  std::optional<std::chrono::local_seconds> toLocal(std::chrono::system_clock::time_point tp, std::string_view tzName) {
    GTimeZoneGuard guard(tzName);
    if (guard.tz == nullptr) {
      return std::nullopt;
    }
    const std::int64_t utcSec = std::chrono::floor<std::chrono::seconds>(tp).time_since_epoch().count();
    const std::int64_t offset = offsetAtUniversal(guard.tz, utcSec);
    return std::chrono::local_seconds{std::chrono::seconds{utcSec + offset}};
  }

  std::optional<std::chrono::system_clock::time_point>
  toSystem(std::chrono::local_seconds local, bool lenient, std::string_view tzName) {
    GTimeZoneGuard guard(tzName);
    if (guard.tz == nullptr) {
      return std::nullopt;
    }

    const std::int64_t localSec = local.time_since_epoch().count();
    const gint ivStd = g_time_zone_find_interval(guard.tz, G_TIME_TYPE_STANDARD, localSec);
    const gint ivDst = g_time_zone_find_interval(guard.tz, G_TIME_TYPE_DAYLIGHT, localSec);

    std::optional<std::int64_t> candStd;
    if (ivStd >= 0) {
      const std::int64_t off = static_cast<std::int64_t>(g_time_zone_get_offset(guard.tz, ivStd));
      const std::int64_t utc = localSec - off;
      if (offsetAtUniversal(guard.tz, utc) == off) {
        candStd = utc;
      }
    }

    std::optional<std::int64_t> candDst;
    if (ivDst >= 0) {
      const std::int64_t off = static_cast<std::int64_t>(g_time_zone_get_offset(guard.tz, ivDst));
      const std::int64_t utc = localSec - off;
      if (offsetAtUniversal(guard.tz, utc) == off) {
        candDst = utc;
      }
    }

    if (candStd.has_value() && candDst.has_value()) {
      if (*candStd != *candDst && !lenient) {
        return std::nullopt;
      }
      const std::int64_t chosen = std::min(*candStd, *candDst);
      return std::chrono::system_clock::time_point{std::chrono::seconds{chosen}};
    }
    if (candStd.has_value()) {
      return std::chrono::system_clock::time_point{std::chrono::seconds{*candStd}};
    }
    if (candDst.has_value()) {
      return std::chrono::system_clock::time_point{std::chrono::seconds{*candDst}};
    }

    // Spring-forward nonexistent local time.
    if (!lenient) {
      return std::nullopt;
    }

    // Locate the exact transition instant bracketing the gap (matches std::chrono::choose::earliest).
    const std::int64_t offBefore = offsetAtUniversal(guard.tz, localSec - 86400);
    const std::int64_t offAfter = offsetAtUniversal(guard.tz, localSec + 86400);
    std::int64_t lo = localSec - std::max(offBefore, offAfter) - 1;
    std::int64_t hi = localSec - std::min(offBefore, offAfter) + 1;
    while (lo + 1 < hi) {
      const std::int64_t mid = lo + (hi - lo) / 2;
      if (mid + offsetAtUniversal(guard.tz, mid) < localSec) {
        lo = mid;
      } else {
        hi = mid;
      }
    }
    return std::chrono::system_clock::time_point{std::chrono::seconds{hi}};
  }

  std::optional<ZoneInfo> zoneInfo(std::chrono::sys_seconds tp, std::string_view tzName) {
    GTimeZoneGuard guard(tzName);
    if (guard.tz == nullptr) {
      return std::nullopt;
    }
    const std::int64_t utcSec = tp.time_since_epoch().count();
    const gint iv = g_time_zone_find_interval(guard.tz, G_TIME_TYPE_UNIVERSAL, utcSec);
    if (iv < 0) {
      return std::nullopt;
    }
    const gchar* abbrev = g_time_zone_get_abbreviation(guard.tz, iv);
    return ZoneInfo{
        .offset = std::chrono::seconds{g_time_zone_get_offset(guard.tz, iv)},
        .isDst = g_time_zone_is_dst(guard.tz, iv) != FALSE,
        .abbrev = abbrev != nullptr ? std::string(abbrev) : std::string{},
    };
  }

#endif

} // namespace noctalia::tz
