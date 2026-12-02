#include "platform/freebsd/freebsd_power_dim_overlay.h"
#include "tests/test_check.h"
#include "wayland/wayland_seat.h"

#include <chrono>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace {

  using Action = noctalia::platform::freebsd::PowerDimOverlay::Action;
  using Mode = noctalia::platform::freebsd::PowerDimOverlay::Mode;
  using noctalia::platform::freebsd::PowerDimOverlay;

  KeyboardEvent makeKey(std::uint32_t sym, bool pressed = true) {
    return KeyboardEvent{
        .sym = sym,
        .pressed = pressed,
    };
  }

  PointerEvent makePointer() {
    return PointerEvent{
        .type = PointerEvent::Type::Motion,
        .sx = 100.0,
        .sy = 100.0,
    };
  }

} // namespace

int main() {
  TEST_CHECK(PowerDimOverlay::kConfirmDuration == std::chrono::seconds{30});
  TEST_CHECK(PowerDimOverlay::kConfirmBackdropOpacity > 0.0F);
  TEST_CHECK(PowerDimOverlay::kTargetOpacity >= PowerDimOverlay::kConfirmBackdropOpacity);
  TEST_CHECK(PowerDimOverlay::kTargetOpacity < 1.0F);
  TEST_CHECK(PowerDimOverlay::kFadeDuration.count() > 0);

  TEST_CHECK(PowerDimOverlay::countdownSubtitle(Action::Reboot, 30) == "Restarting automatically in 30 seconds");
  TEST_CHECK(PowerDimOverlay::countdownSubtitle(Action::Reboot, 1) == "Restarting automatically in 1 second");
  TEST_CHECK(PowerDimOverlay::countdownSubtitle(Action::Shutdown, 30) == "Shutting down automatically in 30 seconds");
  TEST_CHECK(PowerDimOverlay::countdownSubtitle(Action::Shutdown, 1) == "Shutting down automatically in 1 second");
  TEST_CHECK(PowerDimOverlay::transitioningText(Action::Reboot) == "Restarting\xE2\x80\xA6");
  TEST_CHECK(PowerDimOverlay::transitioningText(Action::Shutdown) == "Shutting down\xE2\x80\xA6");

  PowerDimOverlay overlay;
  TEST_CHECK(!overlay.isActive());
  TEST_CHECK(overlay.mode() == Mode::Hidden);
  TEST_CHECK(!overlay.action().has_value());
  TEST_CHECK(overlay.remainingSeconds() == 0);
  TEST_CHECK(!overlay.onPointerEvent(makePointer()));
  TEST_CHECK(!overlay.onKeyboardEvent(makeKey(XKB_KEY_Escape)));

  // Output changes while inactive must remain safe and keep the overlay hidden.
  overlay.onOutputChange();
  TEST_CHECK(!overlay.isActive());

  // Confirmation flow with explicit cancel() returns cleanly to Hidden without confirming.
  int confirmCount = 0;
  int cancelCount = 0;
  overlay.showConfirmation(Action::Reboot, [&] { ++confirmCount; }, [&] { ++cancelCount; });
  TEST_CHECK(overlay.isActive());
  TEST_CHECK(overlay.mode() == Mode::Confirming);
  TEST_CHECK(overlay.action() == Action::Reboot);
  TEST_CHECK(overlay.remainingSeconds() >= 29 && overlay.remainingSeconds() <= 30);
  overlay.cancel();
  TEST_CHECK(confirmCount == 0);
  TEST_CHECK(cancelCount == 1);
  TEST_CHECK(!overlay.isActive());
  TEST_CHECK(overlay.mode() == Mode::Hidden);
  TEST_CHECK(!overlay.action().has_value());

  // Escape cancels while Confirming.
  confirmCount = 0;
  cancelCount = 0;
  overlay.showConfirmation(Action::Shutdown, [&] { ++confirmCount; }, [&] { ++cancelCount; });
  TEST_CHECK(overlay.onKeyboardEvent(makeKey(XKB_KEY_Escape)));
  TEST_CHECK(confirmCount == 0);
  TEST_CHECK(cancelCount == 1);
  TEST_CHECK(overlay.mode() == Mode::Hidden);

  // Tab/Right moves focus from Confirm to Cancel; Return then cancels.
  confirmCount = 0;
  cancelCount = 0;
  overlay.showConfirmation(Action::Reboot, [&] { ++confirmCount; }, [&] { ++cancelCount; });
  TEST_CHECK(overlay.onKeyboardEvent(makeKey(XKB_KEY_Tab)));
  TEST_CHECK(overlay.onKeyboardEvent(makeKey(XKB_KEY_Return)));
  TEST_CHECK(confirmCount == 0);
  TEST_CHECK(cancelCount == 1);
  TEST_CHECK(overlay.mode() == Mode::Hidden);

  // Default focus is Confirm; Return triggers confirmation and locks UI in Transitioning mode.
  confirmCount = 0;
  cancelCount = 0;
  overlay.showConfirmation(Action::Shutdown, [&] { ++confirmCount; }, [&] { ++cancelCount; });
  TEST_CHECK(overlay.onKeyboardEvent(makeKey(XKB_KEY_Return)));
  TEST_CHECK(confirmCount == 1);
  TEST_CHECK(cancelCount == 0);
  TEST_CHECK(overlay.isActive());
  TEST_CHECK(overlay.mode() == Mode::Transitioning);
  TEST_CHECK(overlay.action() == Action::Shutdown);

  // While Transitioning, cancel()/showConfirmation() are ignored and all input is blocked.
  overlay.cancel();
  overlay.showConfirmation(Action::Reboot, [&] { ++confirmCount; }, [&] { ++cancelCount; });
  TEST_CHECK(overlay.mode() == Mode::Transitioning);
  TEST_CHECK(confirmCount == 1);
  TEST_CHECK(cancelCount == 0);
  TEST_CHECK(overlay.onPointerEvent(makePointer()));
  TEST_CHECK(overlay.onKeyboardEvent(makeKey(XKB_KEY_Escape)));
  TEST_CHECK(overlay.mode() == Mode::Transitioning);

  // Direct show() and hide() remain idempotent and release input blocking when hidden.
  overlay.show(Action::Reboot);
  TEST_CHECK(overlay.mode() == Mode::Transitioning);
  TEST_CHECK(overlay.action() == Action::Reboot);

  overlay.hide();
  TEST_CHECK(!overlay.isActive());
  TEST_CHECK(overlay.mode() == Mode::Hidden);
  TEST_CHECK(!overlay.onPointerEvent(makePointer()));
  TEST_CHECK(!overlay.onKeyboardEvent(makeKey(XKB_KEY_Return)));
  overlay.hide();
  TEST_CHECK(!overlay.isActive());

  return 0;
}
