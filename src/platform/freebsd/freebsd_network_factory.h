#pragma once

#include "dbus/network/network_backend_bundle.h"

class SystemBus;

class FreebsdNetworkFactoryImpl {
public:
  static constexpr bool kSupported = true;

  static NetworkBackendBundle create(SystemBus* systemBus);
};
