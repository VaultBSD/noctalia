#include "platform/freebsd/charge_limit_section.h"

#include "dbus/power/power_profiles_service.h"
#include "dbus/upower/upower_service.h"
#include "i18n/i18n.h"
#include "shell/panel/panel_manager.h"
#include "ui/builders.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"
#include "ui/controls/slider.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <string>

namespace noctalia::platform::freebsd {

  namespace {

    constexpr auto kAutoSaveDelay = std::chrono::seconds(3);

  } // namespace

  bool ChargeLimitSection::dragging() const noexcept { return m_slider != nullptr && m_slider->dragging(); }

  void ChargeLimitSection::build(Flex& card, float scale, UPowerService* upower, PowerProfilesService* powerProfiles) {
    m_upower = upower;
    m_powerProfiles = powerProfiles;

    if constexpr (PowerProfilesService::kChargeLimitSupported) {
      auto sliderSection = ui::column({
          .out = &m_section,
          .align = FlexAlign::Stretch,
          .gap = Style::spaceXs * scale,
          .visible = false,
      });
      sliderSection->addChild(
          ui::row(
              {.align = FlexAlign::Center, .gap = Style::spaceSm * scale},
              ui::label({
                  .text = i18n::tr("control-center.power.charging.limit-label"),
                  .fontSize = Style::fontSizeBody * scale,
                  .color = colorSpecFromRole(ColorRole::OnSurface),
                  .flexGrow = 1.0F,
              }),
              ui::label({
                  .out = &m_valueLabel,
                  .text = "100%",
                  .fontSize = Style::fontSizeBody * scale,
                  .fontWeight = FontWeight::Bold,
                  .color = colorSpecFromRole(ColorRole::Primary),
                  .minWidth = Style::controlHeightLg * scale,
              })
          )
      );
      sliderSection->addChild(
          ui::slider({
              .out = &m_slider,
              .minValue = 40.0,
              .maxValue = 100.0,
              .step = 1.0,
              .value = 100.0,
              .trackHeight = Style::sliderTrackHeight * scale,
              .thumbSize = Style::sliderThumbSize * scale,
              .controlHeight = Style::controlHeight * scale,
              .flexGrow = 1.0F,
              .onValueChanged =
                  [this](double value) {
                    if (m_syncingSlider || m_powerProfiles == nullptr) {
                      return;
                    }
                    const auto& cl = m_powerProfiles->chargeLimit();
                    const auto minBound = static_cast<long>(cl.minEndThreshold);
                    const auto maxBound = static_cast<long>(cl.maxEndThreshold);
                    const auto clamped = static_cast<std::uint32_t>(std::clamp(std::lround(value), minBound, maxBound));
                    if (m_valueLabel != nullptr) {
                      m_valueLabel->setText(std::to_string(clamped) + "%");
                    }
                    if (clamped == cl.endThreshold) {
                      m_pendingPercent.reset();
                      m_saveTimer.stop();
                      if (m_statusLabel != nullptr) {
                        m_statusLabel->setVisible(cl.requestPending);
                      }
                      return;
                    }
                    m_pendingPercent = clamped;
                    if (m_slider != nullptr && m_slider->dragging()) {
                      // Defer countdown until drag ends; save after 3s of user inactivity.
                      m_saveTimer.stop();
                      if (m_statusLabel != nullptr) {
                        m_statusLabel->setText(i18n::tr("control-center.power.charging.limit-pending"));
                        m_statusLabel->setVisible(true);
                      }
                    } else {
                      scheduleAutoSave();
                    }
                  },
              .onDragEnd =
                  [this] {
                    if (m_pendingPercent.has_value()) {
                      scheduleAutoSave();
                      PanelManager::instance().refresh();
                    }
                  },
          })
      );
      sliderSection->addChild(
          ui::label({
              .out = &m_statusLabel,
              .text = "",
              .fontSize = Style::fontSizeCaption * scale,
              .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
              .visible = false,
          })
      );
      sliderSection->addChild(
          ui::label({
              .out = &m_errorLabel,
              .text = "",
              .fontSize = Style::fontSizeCaption * scale,
              .color = colorSpecFromRole(ColorRole::Error),
              .visible = false,
          })
      );
      card.addChild(std::move(sliderSection));
    } else {
      (void)card;
      (void)scale;
    }
  }

  void ChargeLimitSection::onClose() {
    if (m_pendingPercent.has_value() && !dragging()) {
      commitPending();
    }
    m_saveTimer.stop();
    m_pendingPercent.reset();
    m_savingTarget.reset();
    m_section = nullptr;
    m_valueLabel = nullptr;
    m_slider = nullptr;
    m_statusLabel = nullptr;
    m_errorLabel = nullptr;
  }

  void ChargeLimitSection::scheduleAutoSave() {
    m_saveTimer.start(kAutoSaveDelay, [this] { commitPending(); });
    if (m_statusLabel != nullptr) {
      m_statusLabel->setText(i18n::tr("control-center.power.charging.limit-pending"));
      m_statusLabel->setVisible(true);
    }
  }

  void ChargeLimitSection::commitPending() {
    if (!m_pendingPercent.has_value() || m_powerProfiles == nullptr) {
      return;
    }
    if (m_slider != nullptr && m_slider->dragging()) {
      return;
    }

    const bool onAc = m_upower != nullptr && m_upower->externalPowerConnected().value_or(false);
    const auto& cl = m_powerProfiles->chargeLimit();
    const std::uint32_t target = *m_pendingPercent;
    m_pendingPercent.reset();
    if (!shouldShow(cl.supported, onAc) || target == cl.endThreshold) {
      m_savingTarget.reset();
      if (m_statusLabel != nullptr) {
        m_statusLabel->setVisible(cl.requestPending);
      }
      return;
    }

    // Hold target across the synchronous requestPending callback so the thumb does not jump back while saving.
    m_savingTarget = target;
    const bool dispatched = m_powerProfiles->setChargeEndThreshold(target);
    if (!dispatched) {
      m_savingTarget.reset();
    }
    if (m_statusLabel != nullptr) {
      if (dispatched) {
        m_statusLabel->setText(i18n::tr("control-center.power.charging.limit-saving"));
        m_statusLabel->setVisible(true);
      } else {
        m_statusLabel->setVisible(cl.requestPending);
      }
    }
    PanelManager::instance().refresh();
  }

  bool ChargeLimitSection::sync(UPowerService* upower, PowerProfilesService* powerProfiles) {
    m_upower = upower;
    m_powerProfiles = powerProfiles;

    if constexpr (!PowerProfilesService::kChargeLimitSupported) {
      if (m_section != nullptr) {
        m_section->setVisible(false);
      }
      return false;
    }

    if (m_section == nullptr || m_slider == nullptr) {
      return false;
    }

    const bool onAc = m_upower != nullptr && m_upower->externalPowerConnected().value_or(false);
    const bool supported = m_powerProfiles != nullptr && m_powerProfiles->chargeLimit().supported;
    if (!shouldShow(supported, onAc)) {
      m_section->setVisible(false);
      m_saveTimer.stop();
      m_pendingPercent.reset();
      m_savingTarget.reset();
      return false;
    }

    const auto& cl = m_powerProfiles->chargeLimit();
    if (!cl.requestPending) {
      m_savingTarget.reset();
    }
    m_section->setVisible(true);
    m_slider->setEnabled(!cl.requestPending);

    if (!m_slider->dragging()) {
      const auto minBound = static_cast<double>(cl.minEndThreshold);
      const auto maxBound = static_cast<double>(cl.maxEndThreshold);
      const std::uint32_t rawDisplay = m_pendingPercent.has_value()
          ? *m_pendingPercent
          : (cl.requestPending && m_savingTarget.has_value() ? *m_savingTarget : cl.endThreshold);
      const std::uint32_t displayPercent = std::clamp(rawDisplay, cl.minEndThreshold, cl.maxEndThreshold);
      m_syncingSlider = true;
      if (m_slider->minValue() != minBound || m_slider->maxValue() != maxBound) {
        m_slider->setRange(minBound, maxBound);
      }
      m_slider->setValue(static_cast<double>(displayPercent));
      m_syncingSlider = false;
      if (m_valueLabel != nullptr) {
        m_valueLabel->setText(std::to_string(displayPercent) + "%");
      }
    }

    if (m_statusLabel != nullptr) {
      if (cl.requestPending) {
        m_statusLabel->setText(i18n::tr("control-center.power.charging.limit-saving"));
        m_statusLabel->setVisible(true);
      } else if (m_pendingPercent.has_value()) {
        m_statusLabel->setText(i18n::tr("control-center.power.charging.limit-pending"));
        m_statusLabel->setVisible(true);
      } else {
        m_statusLabel->setVisible(false);
      }
    }

    if (m_errorLabel != nullptr) {
      const bool hasError = cl.operationError != PowerChargeLimitError::None;
      m_errorLabel->setVisible(hasError);
      if (hasError) {
        m_errorLabel->setText(
            i18n::tr(
                cl.operationError == PowerChargeLimitError::PermissionDenied
                    ? "control-center.power.charging.error-denied"
                    : "control-center.power.charging.error-failed"
            )
        );
      }
    }
    return true;
  }

} // namespace noctalia::platform::freebsd
