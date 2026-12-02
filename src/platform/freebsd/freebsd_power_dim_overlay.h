#pragma once

#include "render/animation/animation_manager.h"
#include "shell/wayland/layer_surface.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <vector>

class Box;
class RenderContext;
class WaylandConnection;

namespace noctalia::platform::freebsd {

  /// Fullscreen dimming and input-blocking overlay shown while a reboot or
  /// shutdown request is in flight on FreeBSD.
  class PowerDimOverlay {
  public:
    static constexpr float kTargetOpacity = 0.72F;
    static constexpr std::chrono::milliseconds kFadeDuration{280};

    PowerDimOverlay();
    ~PowerDimOverlay();

    PowerDimOverlay(const PowerDimOverlay&) = delete;
    PowerDimOverlay& operator=(const PowerDimOverlay&) = delete;
    PowerDimOverlay(PowerDimOverlay&&) = delete;
    PowerDimOverlay& operator=(PowerDimOverlay&&) = delete;

    void initialize(WaylandConnection& wayland, RenderContext* renderContext);
    void onOutputChange();

    void show();
    void hide();

    [[nodiscard]] bool isActive() const noexcept { return m_active; }

  private:
    struct Instance {
      Instance();
      ~Instance();

      wl_output* output = nullptr;
      std::unique_ptr<LayerSurface> surface;
      AnimationManager animations;
      std::unique_ptr<Node> sceneRoot;
      Box* dim = nullptr;
      AnimationManager::Id fadeAnimId = 0;
      bool pendingFadeIn = false;
    };

    void ensureSurfaces(bool fadeIn);
    bool surfacesMatchOutputs() const;
    void destroySurfaces();
    void prepareFrame(Instance& inst, bool needsUpdate, bool needsLayout);
    void buildScene(Instance& inst, std::uint32_t width, std::uint32_t height, bool fadeIn);
    void startFadeIn(Instance& inst);

    WaylandConnection* m_wayland = nullptr;
    RenderContext* m_renderContext = nullptr;
    std::vector<std::unique_ptr<Instance>> m_instances;
    bool m_active = false;
  };

} // namespace noctalia::platform::freebsd
