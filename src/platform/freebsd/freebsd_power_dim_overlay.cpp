#include "platform/freebsd/freebsd_power_dim_overlay.h"

#include "core/deferred_call.h"
#include "core/input/keybind_matcher.h"
#include "core/log.h"
#include "core/ui_phase.h"
#include "render/render_context.h"
#include "render/scene/node.h"
#include "shell/session/countdown_ring.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/glyph.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "wayland/wayland_connection.h"
#include "wayland/wayland_seat.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <utility>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace noctalia::platform::freebsd {

  namespace {

    constexpr Logger kLog("session");

    class BoolScopeGuard {
    public:
      explicit BoolScopeGuard(bool& flag) noexcept : m_flag(flag), m_previous(flag) { m_flag = true; }
      ~BoolScopeGuard() { m_flag = m_previous; }

      BoolScopeGuard(const BoolScopeGuard&) = delete;
      BoolScopeGuard& operator=(const BoolScopeGuard&) = delete;

    private:
      bool& m_flag;
      bool m_previous;
    };

    bool outputEligible(const WaylandOutput& output) noexcept {
      return output.done && output.output != nullptr && output.hasUsableGeometry();
    }

  } // namespace

  PowerDimOverlay::PowerDimOverlay() = default;

  PowerDimOverlay::~PowerDimOverlay() {
    if (m_alive) {
      *m_alive = false;
    }
    m_countdownTimer.stop();
    m_onConfirm = {};
    m_onCancel = {};
    destroySurfaces();
  }

  PowerDimOverlay::Instance::Instance() = default;

  PowerDimOverlay::Instance::~Instance() = default;

  void PowerDimOverlay::initialize(WaylandConnection& wayland, RenderContext* renderContext) {
    m_wayland = &wayland;
    m_renderContext = renderContext;
  }

  std::string PowerDimOverlay::countdownSubtitle(Action action, int seconds) {
    const int clamped = std::max(0, seconds);
    if (action == Action::Reboot) {
      return clamped == 1 ? "Restarting automatically in 1 second"
                          : std::format("Restarting automatically in {} seconds", clamped);
    }
    return clamped == 1 ? "Shutting down automatically in 1 second"
                        : std::format("Shutting down automatically in {} seconds", clamped);
  }

  std::string_view PowerDimOverlay::transitioningText(Action action) {
    return action == Action::Reboot ? "Restarting\xE2\x80\xA6" : "Shutting down\xE2\x80\xA6";
  }

  int PowerDimOverlay::remainingSeconds() const noexcept {
    if (m_mode != Mode::Confirming) {
      return 0;
    }
    const auto now = std::chrono::steady_clock::now();
    if (m_confirmDeadline <= now) {
      return 0;
    }
    const auto remainingMs = std::chrono::duration_cast<std::chrono::milliseconds>(m_confirmDeadline - now).count();
    const int seconds = static_cast<int>((remainingMs + 999) / 1000);
    return std::clamp(seconds, 1, static_cast<int>(kConfirmDuration.count()));
  }

  float PowerDimOverlay::countdownProgress() const noexcept {
    if (m_mode != Mode::Confirming) {
      return 0.0F;
    }
    const auto now = std::chrono::steady_clock::now();
    if (m_confirmDeadline <= now) {
      return 0.0F;
    }
    const auto totalMs =
        static_cast<double>(std::chrono::duration_cast<std::chrono::milliseconds>(kConfirmDuration).count());
    const auto remainingMs =
        static_cast<double>(std::chrono::duration_cast<std::chrono::milliseconds>(m_confirmDeadline - now).count());
    return static_cast<float>(std::clamp(remainingMs / totalMs, 0.0, 1.0));
  }

  float PowerDimOverlay::targetBackdropOpacity() const noexcept {
    switch (m_mode) {
    case Mode::Hidden:
      return 0.0F;
    case Mode::Confirming:
      return kConfirmBackdropOpacity;
    case Mode::Transitioning:
      return kTargetOpacity;
    }
    return 0.0F;
  }

  void PowerDimOverlay::onOutputChange() {
    if (m_mode == Mode::Hidden) {
      if (!m_instances.empty()) {
        destroySurfaces();
      }
      return;
    }

    if (!surfacesMatchOutputs()) {
      destroySurfaces();
      ensureSurfaces(/*fadeIn=*/false);
      syncAllInstances(/*fadeBackdrop=*/false);
    }
  }

  void PowerDimOverlay::show(std::optional<Action> action) {
    m_countdownTimer.stop();
    m_onConfirm = {};
    m_onCancel = {};
    if (action.has_value()) {
      m_action = action;
    }

    const bool wasActive = isActive();
    if (m_mode == Mode::Transitioning && (!action.has_value() || m_action == action)) {
      return;
    }

    m_mode = Mode::Transitioning;
    ensureSurfaces(/*fadeIn=*/!wasActive);
    syncAllInstances(/*fadeBackdrop=*/wasActive);
  }

  void
  PowerDimOverlay::showConfirmation(Action action, std::function<void()> onConfirm, std::function<void()> onCancel) {
    if (m_mode == Mode::Transitioning) {
      return;
    }

    const bool wasActive = isActive();
    m_mode = Mode::Confirming;
    m_action = action;
    m_focusedButton = FocusButton::Confirm;
    m_onConfirm = std::move(onConfirm);
    m_onCancel = std::move(onCancel);
    m_confirmDeadline = std::chrono::steady_clock::now() + kConfirmDuration;

    m_countdownTimer.startRepeating(kCountdownTickInterval, [this] { tickCountdown(); });
    ensureSurfaces(/*fadeIn=*/!wasActive);
    syncAllInstances(/*fadeBackdrop=*/wasActive);
  }

  void PowerDimOverlay::confirmNow() {
    if (m_mode != Mode::Confirming) {
      return;
    }

    m_countdownTimer.stop();
    auto onConfirm = std::move(m_onConfirm);
    m_onConfirm = {};
    m_onCancel = {};
    m_mode = Mode::Transitioning;

    syncAllInstances(/*fadeBackdrop=*/true);

    if (onConfirm) {
      onConfirm();
    }
  }

  void PowerDimOverlay::cancel() {
    if (m_mode != Mode::Confirming) {
      return;
    }

    m_countdownTimer.stop();
    auto onCancel = std::move(m_onCancel);
    m_onConfirm = {};
    m_onCancel = {};
    m_mode = Mode::Hidden;
    m_action.reset();

    scheduleDestroySurfacesIfNeeded();

    if (onCancel) {
      onCancel();
    }
  }

  void PowerDimOverlay::hide() {
    m_countdownTimer.stop();
    m_onConfirm = {};
    m_onCancel = {};
    m_mode = Mode::Hidden;
    m_action.reset();

    scheduleDestroySurfacesIfNeeded();
  }

  void PowerDimOverlay::scheduleDestroySurfacesIfNeeded() {
    for (auto& inst : m_instances) {
      if (inst != nullptr) {
        inst->animations.cancelAll();
        inst->fadeAnimId = 0;
        inst->pendingFadeIn = false;
        inst->inputDispatcher.cancelPointerCapture();
        inst->inputDispatcher.setSceneRoot(nullptr);
      }
    }

    if (m_dispatchingInput) {
      const auto alive = m_alive;
      DeferredCall::callLater([this, alive] {
        if (alive && *alive && m_mode == Mode::Hidden) {
          destroySurfaces();
        }
      });
      return;
    }

    destroySurfaces();
  }

  void PowerDimOverlay::tickCountdown() {
    if (m_mode != Mode::Confirming) {
      m_countdownTimer.stop();
      return;
    }

    if (std::chrono::steady_clock::now() >= m_confirmDeadline) {
      confirmNow();
      return;
    }

    const int seconds = remainingSeconds();
    const float progress = countdownProgress();
    for (auto& inst : m_instances) {
      if (inst == nullptr) {
        continue;
      }
      if (inst->ring != nullptr) {
        inst->ring->setProgress(progress);
        inst->ring->setSeconds(seconds);
      }
      if (inst->subtitleLabel != nullptr && m_action.has_value()) {
        inst->subtitleLabel->setText(countdownSubtitle(*m_action, seconds));
      }
      if (inst->surface != nullptr) {
        inst->surface->requestLayout();
        inst->surface->requestRedraw();
      }
    }
  }

  void PowerDimOverlay::ensureSurfaces(bool fadeIn) {
    if (m_mode == Mode::Hidden || m_wayland == nullptr || m_renderContext == nullptr) {
      return;
    }

    if (!m_instances.empty() && !surfacesMatchOutputs()) {
      destroySurfaces();
    }
    if (!m_instances.empty()) {
      return;
    }

    for (const auto& output : m_wayland->outputs()) {
      if (!outputEligible(output)) {
        continue;
      }

      auto inst = std::make_unique<Instance>();
      inst->output = output.output;
      inst->pendingFadeIn = fadeIn;

      auto surfaceConfig = LayerSurfaceConfig{
          .nameSpace = "noctalia-power-dim",
          .layer = LayerShellLayer::Overlay,
          .anchor = LayerShellAnchor::Top | LayerShellAnchor::Bottom | LayerShellAnchor::Left | LayerShellAnchor::Right,
          .width = 0,
          .height = 0,
          // -1: cover exclusive zones (bar/dock) so the whole screen dims during power prompts and transitions.
          .exclusiveZone = -1,
          .keyboard = LayerShellKeyboard::Exclusive,
          .defaultWidth = 1920,
          .defaultHeight = 1080,
      };

      inst->surface = std::make_unique<LayerSurface>(*m_wayland, std::move(surfaceConfig));
      auto* instPtr = inst.get();
      inst->inputDispatcher.setCursorShapeCallback([this](std::uint32_t serial, std::uint32_t shape) {
        if (m_wayland != nullptr) {
          m_wayland->setCursorShape(serial, shape);
        }
      });
      inst->surface->setConfigureCallback([instPtr](std::uint32_t /*width*/, std::uint32_t /*height*/) {
        instPtr->surface->requestLayout();
      });
      inst->surface->setPrepareFrameCallback([this, instPtr](bool needsUpdate, bool needsLayout) {
        prepareFrame(*instPtr, needsUpdate, needsLayout);
      });
      inst->surface->setAnimationManager(&inst->animations);
      inst->surface->setRenderContext(m_renderContext);

      if (!inst->surface->initialize(output.output)) {
        kLog.warn("power dim overlay: failed to initialize layer surface on {}", output.connectorName);
        continue;
      }

      inst->surface->setClickThrough(false);
      inst->surface->requestLayout();
      inst->surface->requestUpdate();

      m_instances.push_back(std::move(inst));
    }
  }

  bool PowerDimOverlay::surfacesMatchOutputs() const {
    if (m_wayland == nullptr) {
      return m_instances.empty();
    }
    const auto& outputs = m_wayland->outputs();
    const auto eligibleCount = static_cast<std::size_t>(std::ranges::count_if(outputs, outputEligible));
    if (m_instances.size() != eligibleCount) {
      return false;
    }
    for (const auto& instance : m_instances) {
      if (instance == nullptr) {
        return false;
      }
      const auto it = std::ranges::find_if(outputs, [&](const WaylandOutput& output) {
        return outputEligible(output) && output.output == instance->output;
      });
      if (it == outputs.end()) {
        return false;
      }
    }
    return true;
  }

  void PowerDimOverlay::destroySurfaces() {
    for (auto& inst : m_instances) {
      if (inst != nullptr) {
        inst->animations.cancelAll();
        inst->fadeAnimId = 0;
        inst->pendingFadeIn = false;
        inst->inputDispatcher.cancelPointerCapture();
        inst->inputDispatcher.setSceneRoot(nullptr);
      }
    }
    m_instances.clear();
  }

  void PowerDimOverlay::prepareFrame(Instance& inst, bool needsUpdate, bool needsLayout) {
    if (m_renderContext == nullptr || inst.surface == nullptr) {
      return;
    }

    const auto width = inst.surface->width();
    const auto height = inst.surface->height();
    if (width == 0 || height == 0) {
      return;
    }

    m_renderContext->makeCurrent(inst.surface->renderTarget());

    const bool needsSceneBuild = inst.sceneRoot == nullptr
        || static_cast<std::uint32_t>(std::round(inst.sceneRoot->width())) != width
        || static_cast<std::uint32_t>(std::round(inst.sceneRoot->height())) != height;
    if (needsSceneBuild) {
      UiPhaseScope layoutPhase(UiPhase::Layout);
      buildScene(inst, width, height, inst.pendingFadeIn);
    }

    if ((needsUpdate || needsLayout || needsSceneBuild) && inst.sceneRoot != nullptr) {
      UiPhaseScope layoutPhase(UiPhase::Layout);
      const auto w = static_cast<float>(width);
      const auto h = static_cast<float>(height);
      if (inst.dim != nullptr) {
        inst.dim->setPosition(0.0F, 0.0F);
        inst.dim->setSize(w, h);
      }

      Renderer& renderer = inst.surface->renderTarget().renderer();

      if (inst.card != nullptr && inst.cardContent != nullptr && inst.card->visible()) {
        const float maxCardWidth = std::clamp(392.0F, 240.0F, std::max(240.0F, w - 32.0F));
        const float minCardWidth = std::min(340.0F, maxCardWidth);
        inst.cardContent->setMinWidth(minCardWidth);
        inst.cardContent->setMaxWidth(maxCardWidth);
        const LayoutSize measured = inst.cardContent->measure(renderer, LayoutConstraints{.maxWidth = maxCardWidth});
        const float cardW = std::clamp(measured.width, minCardWidth, maxCardWidth);
        const float cardH = measured.height;
        inst.card->setPosition(std::round((w - cardW) * 0.5F), std::round((h - cardH) * 0.5F));
        inst.card->setSize(cardW, cardH);
        inst.cardContent->setPosition(0.0F, 0.0F);
        inst.cardContent->setSize(cardW, cardH);
        inst.cardContent->layout(renderer);
        if (inst.confirmButton != nullptr) {
          inst.confirmButton->updateInputArea();
        }
        if (inst.cancelButton != nullptr) {
          inst.cancelButton->updateInputArea();
        }
      }

      if (inst.statusBox != nullptr && inst.statusBox->visible()) {
        const LayoutSize statusMeasured =
            inst.statusBox->measure(renderer, LayoutConstraints{.maxWidth = std::max(120.0F, w - 32.0F)});
        inst.statusBox->setPosition(
            std::round((w - statusMeasured.width) * 0.5F), std::round((h - statusMeasured.height) * 0.5F)
        );
        inst.statusBox->setSize(statusMeasured.width, statusMeasured.height);
        inst.statusBox->layout(renderer);
      }

      if (inst.pendingFadeIn) {
        inst.pendingFadeIn = false;
        startFadeTo(inst, targetBackdropOpacity());
      }
    }
  }

  void PowerDimOverlay::buildScene(Instance& inst, std::uint32_t width, std::uint32_t height, bool fadeIn) {
    uiAssertNotRendering("PowerDimOverlay::buildScene");
    if (m_renderContext == nullptr) {
      return;
    }

    if (inst.fadeAnimId != 0) {
      inst.animations.cancel(inst.fadeAnimId);
      inst.fadeAnimId = 0;
    }
    inst.inputDispatcher.cancelPointerCapture();
    inst.inputDispatcher.setSceneRoot(nullptr);

    const auto w = static_cast<float>(width);
    const auto h = static_cast<float>(height);

    inst.sceneRoot = ui::node({});
    inst.sceneRoot->setAnimationManager(&inst.animations);
    inst.sceneRoot->setSize(w, h);
    inst.sceneRoot->setOpacity(1.0F);
    inst.surface->setSceneRoot(inst.sceneRoot.get());

    auto dim = ui::box({
        .out = &inst.dim,
        .fill = fixedColorSpec(rgba(0.0F, 0.0F, 0.0F, 1.0F)),
        .width = w,
        .height = h,
        .opacity = fadeIn ? 0.0F : targetBackdropOpacity(),
        .configure = [](Box& box) {
          box.setPosition(0.0F, 0.0F);
          box.setZIndex(0);
        },
    });
    inst.sceneRoot->addChild(std::move(dim));

    auto ringNode = std::make_unique<CountdownRing>();
    ringNode->setRingSize(84.0F);
    ringNode->setThickness(6.0F);
    ringNode->setFontSize(26.0F);
    inst.ring = ringNode.get();

    auto card = ui::box({
        .out = &inst.card,
        .visible = (m_mode == Mode::Confirming),
        .configure = [](Box& box) {
          box.setDialogStyle();
          box.setZIndex(1);
        },
    });

    auto cardContent = ui::column(
        {
            .out = &inst.cardContent,
            .align = FlexAlign::Center,
            .justify = FlexJustify::Center,
            .gap = Style::spaceMd,
            .padding = 28.0F,
        },
        std::move(ringNode),
        ui::label({
            .out = &inst.titleLabel,
            .text = "Restart System",
            .fontSize = Style::fontSizeHeader,
            .fontWeight = FontWeight::Bold,
            .color = colorSpecFromRole(ColorRole::OnSurface),
            .textAlign = TextAlign::Center,
        }),
        ui::label({
            .out = &inst.subtitleLabel,
            .text = "",
            .fontSize = Style::fontSizeBody,
            .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
            .textAlign = TextAlign::Center,
        }),
        ui::row(
            {
                .align = FlexAlign::Center,
                .justify = FlexJustify::Center,
                .gap = Style::spaceMd,
            },
            ui::button({
                .out = &inst.confirmButton,
                .text = "Restart",
                .glyph = "reboot",
                .fontSize = Style::fontSizeBody,
                .glyphSize = 18.0F,
                .variant = ButtonVariant::Primary,
                .minWidth = 148.0F,
                .minHeight = Style::controlHeightLg,
                .onClick = [this] { confirmNow(); },
                .configure = [](Button& button) { button.setTabStop(false); },
            }),
            ui::button({
                .out = &inst.cancelButton,
                .text = "Cancel",
                .glyph = "close",
                .fontSize = Style::fontSizeBody,
                .glyphSize = 18.0F,
                .variant = ButtonVariant::Outline,
                .minWidth = 132.0F,
                .minHeight = Style::controlHeightLg,
                .onClick = [this] { cancel(); },
                .configure = [](Button& button) { button.setTabStop(false); },
            })
        )
    );
    card->addChild(std::move(cardContent));
    inst.sceneRoot->addChild(std::move(card));

    const ColorSpec statusColor = fixedColorSpec(rgba(1.0F, 1.0F, 1.0F, 0.88F));
    auto statusBox = ui::column(
        {
            .out = &inst.statusBox,
            .align = FlexAlign::Center,
            .justify = FlexJustify::Center,
            .gap = Style::spaceSm,
            .visible = (m_mode == Mode::Transitioning && m_action.has_value()),
        },
        ui::glyph({
            .out = &inst.statusGlyph,
            .glyph = "reboot",
            .glyphSize = 36.0F,
            .color = statusColor,
        }),
        ui::label({
            .out = &inst.statusLabel,
            .text = "",
            .fontSize = Style::fontSizeHeader,
            .fontWeight = FontWeight::Medium,
            .color = statusColor,
            .textAlign = TextAlign::Center,
        })
    );
    statusBox->setHitTestVisible(false);
    statusBox->setZIndex(1);
    inst.sceneRoot->addChild(std::move(statusBox));

    syncInstanceContent(inst);
    inst.inputDispatcher.setSceneRoot(m_mode == Mode::Confirming ? inst.sceneRoot.get() : nullptr);
  }

  void PowerDimOverlay::syncAllInstances(bool fadeBackdrop) {
    for (auto& inst : m_instances) {
      if (inst == nullptr) {
        continue;
      }
      if (inst->sceneRoot != nullptr) {
        syncInstanceContent(*inst);
        inst->inputDispatcher.cancelPointerCapture();
        if (m_mode != Mode::Confirming) {
          inst->inputDispatcher.pointerLeave();
        }
        inst->inputDispatcher.setSceneRoot(m_mode == Mode::Confirming ? inst->sceneRoot.get() : nullptr);
        if (fadeBackdrop) {
          inst->pendingFadeIn = false;
          startFadeTo(*inst, targetBackdropOpacity());
        } else if (inst->dim != nullptr && !inst->pendingFadeIn) {
          inst->dim->setOpacity(targetBackdropOpacity());
        }
      }
      if (inst->surface != nullptr) {
        inst->surface->requestLayout();
        inst->surface->requestUpdate();
      }
    }
  }

  void PowerDimOverlay::syncInstanceContent(Instance& inst) {
    const Action activeAction = m_action.value_or(Action::Shutdown);
    const bool isReboot = activeAction == Action::Reboot;
    const bool confirming = m_mode == Mode::Confirming;
    const bool showStatus = m_mode == Mode::Transitioning && m_action.has_value();

    if (inst.card != nullptr) {
      inst.card->setVisible(confirming);
    }

    if (confirming) {
      const int seconds = remainingSeconds();
      if (inst.ring != nullptr) {
        inst.ring->setColor(colorSpecFromRole(isReboot ? ColorRole::Primary : ColorRole::Error));
        inst.ring->setProgress(countdownProgress());
        inst.ring->setSeconds(seconds);
      }
      if (inst.titleLabel != nullptr) {
        inst.titleLabel->setText(isReboot ? "Restart System" : "Shut Down System");
      }
      if (inst.subtitleLabel != nullptr) {
        inst.subtitleLabel->setText(countdownSubtitle(activeAction, seconds));
      }
      if (inst.confirmButton != nullptr) {
        inst.confirmButton->setText(isReboot ? "Restart" : "Shut Down");
        inst.confirmButton->setGlyph(isReboot ? "reboot" : "shutdown");
        inst.confirmButton->setVariant(isReboot ? ButtonVariant::Primary : ButtonVariant::Destructive);
        inst.confirmButton->setSelected(m_focusedButton == FocusButton::Confirm);
      }
      if (inst.cancelButton != nullptr) {
        inst.cancelButton->setSelected(m_focusedButton == FocusButton::Cancel);
      }
    }

    if (inst.statusBox != nullptr) {
      inst.statusBox->setVisible(showStatus);
    }
    if (showStatus) {
      if (inst.statusGlyph != nullptr) {
        inst.statusGlyph->setGlyph(isReboot ? "reboot" : "shutdown");
      }
      if (inst.statusLabel != nullptr) {
        inst.statusLabel->setText(transitioningText(activeAction));
      }
    }
  }

  void PowerDimOverlay::syncSelectionVisuals() {
    for (auto& inst : m_instances) {
      if (inst == nullptr) {
        continue;
      }
      if (inst->confirmButton != nullptr) {
        inst->confirmButton->setSelected(m_focusedButton == FocusButton::Confirm);
      }
      if (inst->cancelButton != nullptr) {
        inst->cancelButton->setSelected(m_focusedButton == FocusButton::Cancel);
      }
      if (inst->surface != nullptr) {
        inst->surface->requestRedraw();
      }
    }
  }

  void PowerDimOverlay::startFadeTo(Instance& inst, float targetOpacity) {
    if (inst.dim == nullptr) {
      return;
    }
    if (inst.fadeAnimId != 0) {
      inst.animations.cancel(inst.fadeAnimId);
      inst.fadeAnimId = 0;
    }

    const float start = inst.dim->opacity();
    if (std::abs(targetOpacity - start) < 0.001F) {
      inst.dim->setOpacity(targetOpacity);
      return;
    }

    const auto durationMs = static_cast<float>(kFadeDuration.count());
    Instance* instPtr = &inst;
    Box* dimPtr = inst.dim;
    inst.fadeAnimId = inst.animations.animate(
        start, targetOpacity, durationMs, Easing::EaseOutCubic, [dimPtr](float v) { dimPtr->setOpacity(v); },
        [instPtr] { instPtr->fadeAnimId = 0; }, dimPtr
    );
  }

  bool PowerDimOverlay::onPointerEvent(const PointerEvent& event) {
    if (m_mode == Mode::Hidden) {
      return false;
    }
    if (m_mode == Mode::Transitioning) {
      return true;
    }

    const BoolScopeGuard dispatchingGuard(m_dispatchingInput);

    Instance* target = nullptr;
    for (auto& inst : m_instances) {
      if (inst != nullptr && inst->surface != nullptr && inst->surface->wlSurface() == event.surface) {
        target = inst.get();
        break;
      }
    }
    if (target == nullptr) {
      return true;
    }

    const auto x = static_cast<float>(event.sx);
    const auto y = static_cast<float>(event.sy);
    switch (event.type) {
    case PointerEvent::Type::Enter:
      target->inputDispatcher.pointerEnter(x, y, event.serial);
      break;
    case PointerEvent::Type::Leave:
      target->inputDispatcher.pointerLeave();
      break;
    case PointerEvent::Type::Motion:
      target->inputDispatcher.pointerMotion(x, y, event.serial);
      break;
    case PointerEvent::Type::Button:
      target->inputDispatcher.pointerButton(x, y, event.button, event.pressed, event.serial, event.time, event.touch);
      break;
    case PointerEvent::Type::Axis:
      target->inputDispatcher.pointerAxis(
          x, y, event.axis, event.axisSource, event.axisValue, event.axisDiscrete, event.axisValue120, event.axisLines
      );
      break;
    }

    if (m_mode != Mode::Hidden && target->sceneRoot != nullptr && target->surface != nullptr) {
      if (target->sceneRoot->layoutDirty()) {
        target->surface->requestLayout();
      } else if (target->sceneRoot->paintDirty()) {
        target->surface->requestRedraw();
      }
    }
    return true;
  }

  bool PowerDimOverlay::onKeyboardEvent(const KeyboardEvent& event) {
    if (m_mode == Mode::Hidden) {
      return false;
    }
    if (m_mode == Mode::Transitioning) {
      return true;
    }
    if (!event.pressed || event.preedit) {
      return true;
    }

    const BoolScopeGuard dispatchingGuard(m_dispatchingInput);

    if (KeybindMatcher::matches(KeybindAction::Cancel, event.sym, event.modifiers) || event.sym == XKB_KEY_Escape) {
      cancel();
      return true;
    }

    if (KeybindMatcher::matches(KeybindAction::Left, event.sym, event.modifiers)
        || KeybindMatcher::matches(KeybindAction::Right, event.sym, event.modifiers)
        || event.sym == XKB_KEY_Tab
        || event.sym == XKB_KEY_ISO_Left_Tab) {
      m_focusedButton = m_focusedButton == FocusButton::Confirm ? FocusButton::Cancel : FocusButton::Confirm;
      syncSelectionVisuals();
      return true;
    }

    if (KeybindMatcher::matches(KeybindAction::Validate, event.sym, event.modifiers)
        || event.sym == XKB_KEY_Return
        || event.sym == XKB_KEY_KP_Enter
        || event.sym == XKB_KEY_space) {
      if (m_focusedButton == FocusButton::Confirm) {
        confirmNow();
      } else {
        cancel();
      }
      return true;
    }

    return true;
  }

} // namespace noctalia::platform::freebsd
