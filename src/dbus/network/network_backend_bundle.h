#pragma once

#include "dbus/network/inetwork_service.h"
#include "dbus/network/iwd_secret_agent.h"
#include "dbus/network/network_secret_agent.h"

#include <memory>

struct NetworkBackendBundle {
  std::unique_ptr<INetworkService> service;
  std::unique_ptr<NetworkSecretAgent> nmSecretAgent;
  std::unique_ptr<IwdSecretAgent> iwdSecretAgent;
};
