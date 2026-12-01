#pragma once

#include "core/timer_manager.h"

#include <cstdint>
#include <optional>

class Flex;
class Label;
class PowerProfilesService;
class Slider;
class UPowerService;

namespace noctalia::platform::freebsd {

  class ChargeLimitSection {
  public:
    static bool shouldShow(bool supported, bool onAc) noexcept { return supported && onAc; }

    void build(Flex& card, float scale, UPowerService* upower, PowerProfilesService* powerProfiles);
    bool sync(UPowerService* upower, PowerProfilesService* powerProfiles);
    void onClose();
    bool dragging() const noexcept;

  private:
    void scheduleAutoSave();
    void commitPending();

    UPowerService* m_upower = nullptr;
    PowerProfilesService* m_powerProfiles = nullptr;
    Flex* m_section = nullptr;
    Label* m_valueLabel = nullptr;
    Slider* m_slider = nullptr;
    Label* m_statusLabel = nullptr;
    Label* m_errorLabel = nullptr;
    Timer m_saveTimer;
    std::optional<std::uint32_t> m_pendingPercent;
    std::optional<std::uint32_t> m_savingTarget;
    bool m_syncingSlider = false;
  };

} // namespace noctalia::platform::freebsd
