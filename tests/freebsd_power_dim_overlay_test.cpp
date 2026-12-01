#include "platform/freebsd/freebsd_power_dim_overlay.h"
#include "tests/test_check.h"

int main() {
  using noctalia::platform::freebsd::PowerDimOverlay;

  TEST_CHECK(PowerDimOverlay::kTargetOpacity > 0.0F && PowerDimOverlay::kTargetOpacity < 1.0F);
  TEST_CHECK(PowerDimOverlay::kFadeDuration.count() > 0);

  PowerDimOverlay overlay;
  TEST_CHECK(!overlay.isActive());

  // Output changes while inactive must remain safe and keep the overlay hidden.
  overlay.onOutputChange();
  TEST_CHECK(!overlay.isActive());

  // show() without a live Wayland connection still marks the overlay active and is idempotent.
  overlay.show();
  TEST_CHECK(overlay.isActive());
  overlay.show();
  TEST_CHECK(overlay.isActive());

  overlay.onOutputChange();
  TEST_CHECK(overlay.isActive());

  // hide() clears active state and is safe to invoke repeatedly.
  overlay.hide();
  TEST_CHECK(!overlay.isActive());
  overlay.hide();
  TEST_CHECK(!overlay.isActive());

  return 0;
}
