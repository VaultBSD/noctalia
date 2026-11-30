#include "dbus/network/network_service_factory.h"

#include "core/log.h"
#include "dbus/network/iwd_service.h"
#include "dbus/network/network_manager_service.h"
#include "dbus/network/wpa_supplicant_service.h"
#include "dbus/system_bus.h"

#include <exception>
#include <memory>

namespace {
  constexpr Logger kLog("app");
} // namespace

NetworkBackendBundle LinuxNetworkFactoryImpl::create(SystemBus* systemBus) {
  NetworkBackendBundle bundle;
  if (systemBus == nullptr) {
    return bundle;
  }

  // NetworkManager is preferred, and its backend follows the bus name when NetworkManager starts later
  // or restarts. When its unit is enabled but it is not running yet at startup, the backend waits for it:
  // a wpa_supplicant on the bus then is NetworkManager's own. Otherwise a usable standalone wpa_supplicant
  // or iwd takes over, and without one the NetworkManager backend still waits.
  try {
    bundle.service = std::make_unique<NetworkManagerService>(*systemBus);
  } catch (const std::exception& e) {
    kLog.warn("NetworkManager backend disabled: {}", e.what());
  }

  const bool nmWaiting = bundle.service != nullptr
      && !bundle.service->available()
      && systemBus->systemdUnitEnabled("NetworkManager.service");
  if (nmWaiting) {
    kLog.info("network service waiting for NetworkManager");
  } else if (bundle.service == nullptr || !bundle.service->available()) {
    try {
      bundle.service = std::make_unique<WpaSupplicantService>(*systemBus);
      kLog.info("network service active (wpa_supplicant)");
    } catch (const std::exception& e) {
      kLog.warn("wpa_supplicant unavailable ({}), trying iwd", e.what());
      try {
        bundle.service = std::make_unique<IwdService>(*systemBus);
        kLog.info("network service active (iwd)");
      } catch (const std::exception& e2) {
        kLog.warn("iwd unavailable ({})", e2.what());
      }
    }
  } else {
    kLog.info("network service active");
  }

  try {
    bundle.nmSecretAgent = std::make_unique<NetworkSecretAgent>(*systemBus);
  } catch (const std::exception& e) {
    kLog.warn("network secret agent disabled: {}", e.what());
    bundle.nmSecretAgent.reset();
  }

  // Initialize iwd secret agent if iwd is the active network service.
  if (auto* iwdService = dynamic_cast<IwdService*>(bundle.service.get())) {
    try {
      bundle.iwdSecretAgent = std::make_unique<IwdSecretAgent>(*systemBus);
      iwdService->setSecretAgent(bundle.iwdSecretAgent.get());
    } catch (const std::exception& e) {
      kLog.warn("iwd secret agent disabled: {}", e.what());
      bundle.iwdSecretAgent.reset();
    }
  }

  return bundle;
}
