#pragma once

#include "core/platform_backends.h"
#include "core/platform_service.h"
#include "dbus/network/network_backend_bundle.h"
#include "platform/freebsd/freebsd_network_factory.h"

#include <concepts>

class SystemBus;

namespace noctalia::platform {

  template <typename T>
  concept NetworkFactoryBackend = requires(SystemBus* bus) {
    { T::kSupported } -> std::convertible_to<bool>;
    { T::create(bus) } -> std::same_as<NetworkBackendBundle>;
  };

} // namespace noctalia::platform

class LinuxNetworkFactoryImpl {
public:
  static constexpr bool kSupported = true;

  static NetworkBackendBundle create(SystemBus* systemBus);
};

static_assert(noctalia::platform::NetworkFactoryBackend<NOCTALIA_NETWORK_FACTORY_IMPL>);

class NetworkServiceFactory final : public noctalia::platform::ServiceShell<NOCTALIA_NETWORK_FACTORY_IMPL> {};
