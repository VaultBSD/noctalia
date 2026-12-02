#include "platform/freebsd/freebsd_power_dim_overlay.h"

#include "core/log.h"
#include "core/ui_phase.h"
#include "render/render_context.h"
#include "render/scene/node.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/palette.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace noctalia::platform::freebsd {

  namespace {

    constexpr Logger kLog("session");

    bool outputEligible(const WaylandOutput& output) noexcept {
      return output.done && output.output != nullptr && output.hasUsableGeometry();
    }

  } // namespace

  PowerDimOverlay::PowerDimOverlay() = default;

  PowerDimOverlay::~PowerDimOverlay() { destroySurfaces(); }

  PowerDimOverlay::Instance::Instance() = default;

  PowerDimOverlay::Instance::~Instance() = default;

  void PowerDimOverlay::initialize(WaylandConnection& wayland, RenderContext* renderContext) {
    m_wayland = &wayland;
    m_renderContext = renderContext;
  }

  void PowerDimOverlay::onOutputChange() {
    if (!m_active) {
      if (!m_instances.empty()) {
        destroySurfaces();
      }
      return;
    }

    if (!surfacesMatchOutputs()) {
      destroySurfaces();
      ensureSurfaces(/*fadeIn=*/false);
    }
  }

  void PowerDimOverlay::show() {
    if (m_active) {
      return;
    }
    m_active = true;
    ensureSurfaces(/*fadeIn=*/true);
  }

  void PowerDimOverlay::hide() {
    m_active = false;
    destroySurfaces();
  }

  void PowerDimOverlay::ensureSurfaces(bool fadeIn) {
    if (!m_active || m_wayland == nullptr || m_renderContext == nullptr) {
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
          // -1: cover exclusive zones (bar/dock) so the whole screen dims during power transitions.
          .exclusiveZone = -1,
          .keyboard = LayerShellKeyboard::Exclusive,
          .defaultWidth = 1920,
          .defaultHeight = 1080,
      };

      inst->surface = std::make_unique<LayerSurface>(*m_wayland, std::move(surfaceConfig));
      auto* instPtr = inst.get();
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
      if (inst.dim != nullptr) {
        inst.dim->setPosition(0.0F, 0.0F);
        inst.dim->setSize(static_cast<float>(width), static_cast<float>(height));
      }
      if (inst.pendingFadeIn) {
        inst.pendingFadeIn = false;
        startFadeIn(inst);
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

    const auto w = static_cast<float>(width);
    const auto h = static_cast<float>(height);

    inst.sceneRoot = ui::node({});
    inst.sceneRoot->setAnimationManager(&inst.animations);
    inst.sceneRoot->setSize(w, h);
    inst.sceneRoot->setOpacity(1.0F);
    inst.surface->setSceneRoot(inst.sceneRoot.get());

    auto dim = ui::box({});
    dim->setFill(fixedColorSpec(rgba(0.0F, 0.0F, 0.0F, 1.0F)));
    dim->setOpacity(fadeIn ? 0.0F : kTargetOpacity);
    dim->setPosition(0.0F, 0.0F);
    dim->setSize(w, h);
    inst.dim = static_cast<Box*>(inst.sceneRoot->addChild(std::move(dim)));
  }

  void PowerDimOverlay::startFadeIn(Instance& inst) {
    if (inst.dim == nullptr) {
      return;
    }
    if (inst.fadeAnimId != 0) {
      inst.animations.cancel(inst.fadeAnimId);
      inst.fadeAnimId = 0;
    }

    const float start = inst.dim->opacity();
    const auto durationMs = static_cast<float>(kFadeDuration.count());
    Instance* instPtr = &inst;
    Box* dimPtr = inst.dim;
    inst.fadeAnimId = inst.animations.animate(
        start, kTargetOpacity, durationMs, Easing::EaseOutCubic, [dimPtr](float v) { dimPtr->setOpacity(v); },
        [instPtr] { instPtr->fadeAnimId = 0; }, dimPtr
    );
  }

} // namespace noctalia::platform::freebsd
