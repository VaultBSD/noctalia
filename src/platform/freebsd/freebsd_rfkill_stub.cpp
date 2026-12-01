#include "system/rfkill_helper.h"

RfkillSwitchResult setRfkillSoftBlocked(RfkillDeviceType /*type*/, bool /*softBlocked*/) {
  return {.success = false, .hardBlocked = false, .detail = "rfkill is not supported on this platform"};
}

RfkillSwitchResult setRfkillSoftBlockedForNetInterface(std::string_view /*interfaceName*/, bool /*softBlocked*/) {
  return {.success = false, .hardBlocked = false, .detail = "rfkill is not supported on this platform"};
}

bool isRfkillSoftBlocked(RfkillDeviceType /*type*/) { return false; }
