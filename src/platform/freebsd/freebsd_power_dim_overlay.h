#pragma once

#include "core/timer_manager.h"
#include "render/animation/animation_manager.h"
#include "render/scene/input_dispatcher.h"
#include "shell/wayland/layer_surface.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class Box;
class Button;
class CountdownRing;
class Flex;
class Glyph;
class Label;
class RenderContext;
class WaylandConnection;
struct KeyboardEvent;
struct PointerEvent;

namespace noctalia::platform::freebsd {

  /// Fullscreen KDE-style pre-restart/pre-shutdown confirmation overlay (30s timer
  /// with Restart/Shut Down and Cancel controls) and non-interactive dimming
  /// input-blocker shown while a reboot or shutdown request is executing on FreeBSD.
  class PowerDimOverlay {
  public:
    enum class Mode : std::uint8_t {
      Hidden = 0,
      Confirming,
      Transitioning,
    };

    enum class Action : std::uint8_t {
      Reboot = 0,
      Shutdown,
    };

    static constexpr std::chrono::seconds kConfirmDuration{30};
    static constexpr float kConfirmBackdropOpacity = 0.62F;
    static constexpr float kTargetOpacity = 0.72F;
    static constexpr std::chrono::milliseconds kFadeDuration{280};
    static constexpr std::chrono::milliseconds kCountdownTickInterval{50};

    PowerDimOverlay();
    ~PowerDimOverlay();

    PowerDimOverlay(const PowerDimOverlay&) = delete;
    PowerDimOverlay& operator=(const PowerDimOverlay&) = delete;
    PowerDimOverlay(PowerDimOverlay&&) = delete;
    PowerDimOverlay& operator=(PowerDimOverlay&&) = delete;

    void initialize(WaylandConnection& wayland, RenderContext* renderContext);
    void onOutputChange();

    void show(std::optional<Action> action = std::nullopt);
    void showConfirmation(Action action, std::function<void()> onConfirm, std::function<void()> onCancel = {});
    void confirmNow();
    void cancel();
    void hide();

    [[nodiscard]] bool isActive() const noexcept { return m_mode != Mode::Hidden; }
    [[nodiscard]] Mode mode() const noexcept { return m_mode; }
    [[nodiscard]] std::optional<Action> action() const noexcept { return m_action; }
    [[nodiscard]] int remainingSeconds() const noexcept;

    bool onPointerEvent(const PointerEvent& event);
    bool onKeyboardEvent(const KeyboardEvent& event);

    [[nodiscard]] static std::string countdownSubtitle(Action action, int seconds);
    [[nodiscard]] static std::string_view transitioningText(Action action);

  private:
    enum class FocusButton : std::uint8_t {
      Confirm = 0,
      Cancel,
    };

    struct Instance {
      Instance();
      ~Instance();

      wl_output* output = nullptr;
      std::unique_ptr<LayerSurface> surface;
      AnimationManager animations;
      InputDispatcher inputDispatcher;
      std::unique_ptr<Node> sceneRoot;
      Box* dim = nullptr;
      Box* card = nullptr;
      Flex* cardContent = nullptr;
      CountdownRing* ring = nullptr;
      Label* titleLabel = nullptr;
      Label* subtitleLabel = nullptr;
      Button* confirmButton = nullptr;
      Button* cancelButton = nullptr;
      Flex* statusBox = nullptr;
      Glyph* statusGlyph = nullptr;
      Label* statusLabel = nullptr;
      AnimationManager::Id fadeAnimId = 0;
      bool pendingFadeIn = false;
    };

    void ensureSurfaces(bool fadeIn);
    bool surfacesMatchOutputs() const;
    void destroySurfaces();
    void scheduleDestroySurfacesIfNeeded();
    void prepareFrame(Instance& inst, bool needsUpdate, bool needsLayout);
    void buildScene(Instance& inst, std::uint32_t width, std::uint32_t height, bool fadeIn);
    void syncAllInstances(bool fadeBackdrop);
    void syncInstanceContent(Instance& inst);
    void syncSelectionVisuals();
    void tickCountdown();
    void startFadeTo(Instance& inst, float targetOpacity);
    [[nodiscard]] float targetBackdropOpacity() const noexcept;
    [[nodiscard]] float countdownProgress() const noexcept;

    WaylandConnection* m_wayland = nullptr;
    RenderContext* m_renderContext = nullptr;
    std::vector<std::unique_ptr<Instance>> m_instances;
    Mode m_mode = Mode::Hidden;
    std::optional<Action> m_action;
    FocusButton m_focusedButton = FocusButton::Confirm;
    std::chrono::steady_clock::time_point m_confirmDeadline;
    Timer m_countdownTimer;
    std::function<void()> m_onConfirm;
    std::function<void()> m_onCancel;
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
    bool m_dispatchingInput = false;
  };

} // namespace noctalia::platform::freebsd
