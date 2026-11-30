#include "platform/freebsd/freebsd_network_factory.h"

#include "core/log.h"
#include "dbus/network/wpa_supplicant_service.h"
#include "dbus/system_bus.h"
#include "platform/freebsd/freebsd_network_service.h"

#include <exception>
#include <memory>

namespace {
  constexpr Logger kLog("app");
} // namespace

NetworkBackendBundle FreebsdNetworkFactoryImpl::create(SystemBus* systemBus) {
  NetworkBackendBundle bundle;

  // Prefer D-Bus wpa_supplicant when ports security/wpa_supplicant is active on the system bus.
  if (systemBus != nullptr && systemBus->nameHasOwner("fi.w1.wpa_supplicant1")) {
    try {
      bundle.service = std::make_unique<WpaSupplicantService>(*systemBus);
      kLog.info("network service active (FreeBSD wpa_supplicant D-Bus)");
      return bundle;
    } catch (const std::exception& e) {
      kLog.warn("FreeBSD wpa_supplicant D-Bus unavailable ({}), falling back to native backend", e.what());
    }
  }

  try {
    bundle.service = std::make_unique<FreebsdNetworkService>();
    kLog.info("network service active (FreeBSD native ifconfig/lib80211/wpa_supplicant)");
  } catch (const std::exception& e) {
    kLog.warn("FreeBSD native network backend disabled: {}", e.what());
  }

  return bundle;
}
