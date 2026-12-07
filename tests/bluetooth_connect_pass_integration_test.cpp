#include "core/timer_manager.h"
#include "dbus/bluetooth/bluetooth_agent.h"
#include "dbus/bluetooth/bluetooth_service.h"
#include "dbus/system_bus.h"
#include "notification/notification_manager.h"
#include "notification/notifications.h"
#include "tests/test_check.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

namespace {

  using Props = std::map<std::string, sdbus::Variant>;

  struct MockDevice {
    std::string path;
    bool trusted = true;
    bool connected = false;
    std::unique_ptr<sdbus::IObject> object;
  };

  // Connect() replies are held until the test releases them, so overlapping dispatches stay observable.
  struct ConnectLog {
    std::mutex mutex;
    std::vector<std::string> calls;
    std::vector<std::pair<std::string, sdbus::Result<>>> pending;
    std::size_t maxPending = 0;
  };

} // namespace

int main() {
  auto connection = sdbus::createSessionBusConnection(sdbus::ServiceName{"org.bluez"});
  auto root = sdbus::createObject(*connection, sdbus::ObjectPath{"/"});
  root->addObjectManager();
  auto adapter = sdbus::createObject(*connection, sdbus::ObjectPath{"/org/bluez/hci0"});
  std::mutex adapterMutex;
  bool adapterDiscovering = false;
  std::vector<std::pair<std::string, sdbus::Result<>>> stopDiscoveryPending;
  std::vector<std::string> adapterCallOrder;
  adapter
      ->addVTable(
          sdbus::registerProperty("Powered").withGetter([] { return true; }),
          sdbus::registerProperty("Discovering").withGetter([&] {
            const std::scoped_lock lock(adapterMutex);
            return adapterDiscovering;
          }),
          sdbus::registerMethod("StopDiscovery").implementedAs([&](sdbus::Result<>&& result) {
            const std::scoped_lock lock(adapterMutex);
            adapterCallOrder.emplace_back("StopDiscovery");
            stopDiscoveryPending.emplace_back("StopDiscovery", std::move(result));
          })
      )
      .forInterface("org.bluez.Adapter1");

  ConnectLog log;
  // a/b dial; c is untrusted; d is already connected; e reconnects on its own mid-pass; f is unpaired for Pair().
  std::array<MockDevice, 6> devices{{
      {.path = "/org/bluez/hci0/dev_a"},
      {.path = "/org/bluez/hci0/dev_b"},
      {.path = "/org/bluez/hci0/dev_c", .trusted = false},
      {.path = "/org/bluez/hci0/dev_d", .connected = true},
      {.path = "/org/bluez/hci0/dev_e"},
      {.path = "/org/bluez/hci0/dev_f"},
  }};
  std::mutex deviceMutex;
  std::vector<std::pair<std::string, sdbus::Result<>>> pairPending;
  for (std::size_t i = 0; i < devices.size(); ++i) {
    auto& dev = devices[i];
    const bool isPaired = i < 5;
    dev.object = sdbus::createObject(*connection, sdbus::ObjectPath{dev.path});
    const std::string path = dev.path;
    dev.object
        ->addVTable(
            sdbus::registerProperty("Address").withGetter([path] { return path.substr(path.size() - 1); }),
            sdbus::registerProperty("Paired").withGetter([isPaired] { return isPaired; }),
            sdbus::registerProperty("Trusted").withGetter([&dev, &deviceMutex] {
              const std::scoped_lock lock(deviceMutex);
              return dev.trusted;
            }),
            sdbus::registerProperty("Connected").withGetter([&dev, &deviceMutex] {
              const std::scoped_lock lock(deviceMutex);
              return dev.connected;
            }),
            sdbus::registerMethod("Connect").implementedAs([&log, &adapterMutex, &adapterCallOrder,
                                                            path](sdbus::Result<>&& result) {
              {
                const std::scoped_lock lock(adapterMutex);
                adapterCallOrder.emplace_back("Connect:" + path);
              }
              const std::scoped_lock lock(log.mutex);
              log.calls.push_back(path);
              log.pending.emplace_back(path, std::move(result));
              log.maxPending = std::max(log.maxPending, log.pending.size());
            }),
            sdbus::registerMethod("Pair").implementedAs([&pairPending, &adapterMutex, &adapterCallOrder,
                                                         path](sdbus::Result<>&& result) {
              const std::scoped_lock lock(adapterMutex);
              adapterCallOrder.emplace_back("Pair:" + path);
              pairPending.emplace_back(path, std::move(result));
            })
        )
        .forInterface("org.bluez.Device1");
  }
  connection->enterEventLoopAsync();

  SystemBus bus;
  NotificationManager notifications;
  notify::setInstance(&notifications);
  auto servicePtr = std::make_unique<noctalia::platform::ServiceShell<BluezBluetoothImpl>>(bus, nullptr);
  auto& service = *servicePtr;
  auto pump = [&](std::chrono::milliseconds duration, const std::function<bool()>& done = {}) {
    const auto deadline = std::chrono::steady_clock::now() + duration;
    while (std::chrono::steady_clock::now() < deadline) {
      bus.processPendingEvents();
      TimerManager::instance().tick();
      if (done && done()) {
        return true;
      }
      std::this_thread::sleep_for(1ms);
    }
    return false;
  };
  auto callCount = [&] {
    const std::scoped_lock lock(log.mutex);
    return log.calls.size();
  };
  auto pendingCount = [&] {
    const std::scoped_lock lock(log.mutex);
    return log.pending.size();
  };
  auto setConnected = [&](MockDevice& dev) {
    {
      const std::scoped_lock lock(deviceMutex);
      dev.connected = true;
    }
    dev.object->emitSignal("PropertiesChanged")
        .onInterface("org.freedesktop.DBus.Properties")
        .withArguments(
            std::string{"org.bluez.Device1"}, Props{{"Connected", sdbus::Variant{true}}}, std::vector<std::string>{}
        );
  };
  auto emitPowered = [&](bool powered) {
    adapter->emitSignal("PropertiesChanged")
        .onInterface("org.freedesktop.DBus.Properties")
        .withArguments(
            std::string{"org.bluez.Adapter1"}, Props{{"Powered", sdbus::Variant{powered}}}, std::vector<std::string>{}
        );
    TEST_CHECK(pump(5s, [&] { return service.state().powered == powered; }));
  };
  auto isConnecting = [&](const std::string& path) {
    const auto& list = service.devices();
    const auto it = std::ranges::find(list, path, &BluetoothDeviceInfo::path);
    return it != list.end() && it->connecting;
  };

  TEST_CHECK(pump(5s, [&] { return service.hasStateSnapshot() && service.devices().size() == devices.size(); }));

  // Off by default: startup with a powered adapter dials nothing.
  pump(3s);
  TEST_CHECK(callCount() == 0);

  service.setConnectWhenEnabled(true);
  emitPowered(false);
  emitPowered(true);

  TEST_CHECK(pump(5s, [&] { return pendingCount() == 1; }));
  std::string first;
  {
    const std::scoped_lock lock(log.mutex);
    first = log.pending.front().first;
  }
  TEST_CHECK(first == devices[0].path);
  // The next device waits for this reply, and the resume re-syncs neither restart the pass nor
  // drop the in-flight marker.
  service.refresh();
  service.refresh();
  pump(3s);
  TEST_CHECK(callCount() == 1);
  TEST_CHECK(isConnecting(first));

  // e comes up by itself while the queue is busy, so the pass must skip it.
  setConnected(devices[4]);
  TEST_CHECK(pump(5s, [&] {
    const auto& list = service.devices();
    const auto it = std::ranges::find(list, devices[4].path, &BluetoothDeviceInfo::path);
    return it != list.end() && it->connected;
  }));

  // Release replies one at a time: a failure for the first device, success for the second.
  while (true) {
    std::optional<std::pair<std::string, sdbus::Result<>>> reply;
    {
      const std::scoped_lock lock(log.mutex);
      if (!log.pending.empty()) {
        reply.emplace(std::move(log.pending.front()));
        log.pending.erase(log.pending.begin());
      }
    }
    if (!reply.has_value()) {
      break;
    }
    if (reply->first == first) {
      reply->second.returnError(sdbus::Error(sdbus::Error::Name{"org.bluez.Error.Failed"}, "page-timeout"));
    } else {
      auto* it = std::ranges::find(devices, reply->first, &MockDevice::path);
      TEST_CHECK(it != devices.end());
      setConnected(*it);
      reply->second.returnResults();
    }
    pump(1s, [&] { return pendingCount() > 0; });
  }
  pump(1s);

  std::vector<std::string> calls;
  std::size_t maxPending = 0;
  {
    const std::scoped_lock lock(log.mutex);
    calls = log.calls;
    maxPending = log.maxPending;
  }
  std::ranges::sort(calls);
  TEST_CHECK((calls == std::vector<std::string>{devices[0].path, devices[1].path}));
  TEST_CHECK(maxPending == 1);
  TEST_CHECK(!isConnecting(first));
  // Passive connect-pass misses and passive connect transitions stay silent while connection_notifications is false.
  TEST_CHECK(notifications.all().empty());

  // Explicit user-initiated Connect() failure ALWAYS emits an error toast even when connection_notifications is false.
  TEST_CHECK(service.connect(devices[0].path));
  TEST_CHECK(pump(5s, [&] { return pendingCount() == 1; }));
  {
    std::optional<std::pair<std::string, sdbus::Result<>>> reply;
    {
      const std::scoped_lock lock(log.mutex);
      reply.emplace(std::move(log.pending.front()));
      log.pending.erase(log.pending.begin());
    }
    reply->second.returnError(sdbus::Error(sdbus::Error::Name{"org.bluez.Error.NotReady"}, "HCI connection failed"));
  }
  TEST_CHECK(pump(5s, [&] { return !isConnecting(devices[0].path) && notifications.all().size() == 1; }));
  TEST_CHECK(notifications.all().front().urgency == Urgency::Critical);
  TEST_CHECK(notifications.all().front().body == "HCI connection failed");

  // With connection_notifications enabled, explicit user-initiated Connect() success stays silent while passive
  // transitions emit info toasts.
  service.setConnectionNotifications(true);
  TEST_CHECK(service.connect(devices[0].path));
  TEST_CHECK(pump(5s, [&] { return pendingCount() == 1; }));
  {
    std::optional<std::pair<std::string, sdbus::Result<>>> reply;
    {
      const std::scoped_lock lock(log.mutex);
      reply.emplace(std::move(log.pending.front()));
      log.pending.erase(log.pending.begin());
    }
    setConnected(devices[0]);
    reply->second.returnResults();
  }
  pump(200ms);
  TEST_CHECK(notifications.all().size() == 1);

  setConnected(devices[2]);
  TEST_CHECK(pump(5s, [&] { return notifications.all().size() == 2; }));
  TEST_CHECK(notifications.all().back().urgency == Urgency::Normal);

  // Coalescing & dev->connecting cleared on Connect() success reply even without Connected=true signal.
  {
    const std::scoped_lock lock(deviceMutex);
    devices[1].connected = false;
  }
  adapter->emitSignal("PropertiesChanged")
      .onInterface("org.freedesktop.DBus.Properties")
      .withArguments(std::string{"org.bluez.Device1"}, Props{}, std::vector<std::string>{});
  devices[1]
      .object->emitSignal("PropertiesChanged")
      .onInterface("org.freedesktop.DBus.Properties")
      .withArguments(
          std::string{"org.bluez.Device1"}, Props{{"Connected", sdbus::Variant{false}}}, std::vector<std::string>{}
      );
  TEST_CHECK(pump(5s, [&] {
    const auto& list = service.devices();
    const auto it = std::ranges::find(list, devices[1].path, &BluetoothDeviceInfo::path);
    return it != list.end() && !it->connected;
  }));
  const std::size_t callsBeforeCoalesce = callCount();
  TEST_CHECK(service.connect(devices[1].path));
  TEST_CHECK(isConnecting(devices[1].path));
  // Second connect() while connecting is true must coalesce as a no-op.
  TEST_CHECK(service.connect(devices[1].path));
  TEST_CHECK(pump(5s, [&] { return pendingCount() == 1; }));
  pump(100ms);
  TEST_CHECK(callCount() == callsBeforeCoalesce + 1);
  {
    std::optional<std::pair<std::string, sdbus::Result<>>> reply;
    {
      const std::scoped_lock lock(log.mutex);
      reply.emplace(std::move(log.pending.front()));
      log.pending.erase(log.pending.begin());
    }
    reply->second.returnResults();
  }
  TEST_CHECK(pump(5s, [&] { return !isConnecting(devices[1].path); }));

  // Pair() error and success (without Connected=true) both clear dev->connecting.
  TEST_CHECK(service.pair(devices[5].path));
  TEST_CHECK(isConnecting(devices[5].path));
  TEST_CHECK(pump(5s, [&] {
    const std::scoped_lock lock(adapterMutex);
    return pairPending.size() == 1;
  }));
  {
    std::optional<std::pair<std::string, sdbus::Result<>>> reply;
    {
      const std::scoped_lock lock(adapterMutex);
      reply.emplace(std::move(pairPending.front()));
      pairPending.erase(pairPending.begin());
    }
    reply->second.returnError(sdbus::Error(sdbus::Error::Name{"org.bluez.Error.Failed"}, "pair-failed"));
  }
  TEST_CHECK(pump(5s, [&] { return !isConnecting(devices[5].path); }));

  TEST_CHECK(service.pair(devices[5].path));
  TEST_CHECK(isConnecting(devices[5].path));
  TEST_CHECK(pump(5s, [&] {
    const std::scoped_lock lock(adapterMutex);
    return pairPending.size() == 1;
  }));
  {
    std::optional<std::pair<std::string, sdbus::Result<>>> reply;
    {
      const std::scoped_lock lock(adapterMutex);
      reply.emplace(std::move(pairPending.front()));
      pairPending.erase(pairPending.begin());
    }
    reply->second.returnResults();
  }
  TEST_CHECK(pump(5s, [&] { return !isConnecting(devices[5].path); }));

  // Discovering=true -> StopDiscovery serialized before Connect (even when StopDiscovery returns error).
  {
    const std::scoped_lock lock(adapterMutex);
    adapterDiscovering = true;
    adapterCallOrder.clear();
  }
  adapter->emitSignal("PropertiesChanged")
      .onInterface("org.freedesktop.DBus.Properties")
      .withArguments(
          std::string{"org.bluez.Adapter1"}, Props{{"Discovering", sdbus::Variant{true}}}, std::vector<std::string>{}
      );
  TEST_CHECK(pump(5s, [&] { return service.state().discovering; }));

  TEST_CHECK(service.connect(devices[1].path));
  // UI feedback is immediate while StopDiscovery is in flight; Connect waits for StopDiscovery reply.
  TEST_CHECK(isConnecting(devices[1].path));
  TEST_CHECK(pump(5s, [&] {
    const std::scoped_lock lock(adapterMutex);
    return stopDiscoveryPending.size() == 1;
  }));
  pump(100ms);
  TEST_CHECK(pendingCount() == 0);
  {
    std::optional<std::pair<std::string, sdbus::Result<>>> stopReply;
    {
      const std::scoped_lock lock(adapterMutex);
      stopReply.emplace(std::move(stopDiscoveryPending.front()));
      stopDiscoveryPending.erase(stopDiscoveryPending.begin());
    }
    stopReply->second.returnError(sdbus::Error(sdbus::Error::Name{"org.bluez.Error.Failed"}, "no discovery"));
  }
  TEST_CHECK(pump(5s, [&] { return pendingCount() == 1; }));
  {
    const std::scoped_lock lock(adapterMutex);
    TEST_CHECK((adapterCallOrder == std::vector<std::string>{"StopDiscovery", "Connect:" + devices[1].path}));
    adapterCallOrder.clear();
  }
  {
    std::optional<std::pair<std::string, sdbus::Result<>>> reply;
    {
      const std::scoped_lock lock(log.mutex);
      reply.emplace(std::move(log.pending.front()));
      log.pending.erase(log.pending.begin());
    }
    reply->second.returnResults();
  }
  TEST_CHECK(pump(5s, [&] { return !isConnecting(devices[1].path); }));

  // Discovering=true -> StopDiscovery serialized before Pair(), even when device is already Connected (!paired).
  setConnected(devices[5]);
  TEST_CHECK(pump(5s, [&] {
    const auto& list = service.devices();
    const auto it = std::ranges::find(list, devices[5].path, &BluetoothDeviceInfo::path);
    return it != list.end() && it->connected;
  }));
  TEST_CHECK(service.pair(devices[5].path));
  TEST_CHECK(isConnecting(devices[5].path));
  TEST_CHECK(pump(5s, [&] {
    const std::scoped_lock lock(adapterMutex);
    return stopDiscoveryPending.size() == 1;
  }));
  {
    std::optional<std::pair<std::string, sdbus::Result<>>> stopReply;
    {
      const std::scoped_lock lock(adapterMutex);
      stopReply.emplace(std::move(stopDiscoveryPending.front()));
      stopDiscoveryPending.erase(stopDiscoveryPending.begin());
    }
    stopReply->second.returnResults();
  }
  TEST_CHECK(pump(5s, [&] {
    const std::scoped_lock lock(adapterMutex);
    return pairPending.size() == 1;
  }));
  {
    const std::scoped_lock lock(adapterMutex);
    TEST_CHECK((adapterCallOrder == std::vector<std::string>{"StopDiscovery", "Pair:" + devices[5].path}));
    adapterCallOrder.clear();
  }
  {
    std::optional<std::pair<std::string, sdbus::Result<>>> reply;
    {
      const std::scoped_lock lock(adapterMutex);
      reply.emplace(std::move(pairPending.front()));
      pairPending.erase(pairPending.begin());
    }
    reply->second.returnResults();
  }
  TEST_CHECK(pump(5s, [&] { return !isConnecting(devices[5].path); }));

  // StopDiscovery early-abort when Connected flips true mid-StopDiscovery clears connecting and skips Connect.
  TEST_CHECK(service.connect(devices[1].path));
  TEST_CHECK(isConnecting(devices[1].path));
  TEST_CHECK(pump(5s, [&] {
    const std::scoped_lock lock(adapterMutex);
    return stopDiscoveryPending.size() == 1;
  }));
  setConnected(devices[1]);
  TEST_CHECK(pump(5s, [&] {
    const auto& list = service.devices();
    const auto it = std::ranges::find(list, devices[1].path, &BluetoothDeviceInfo::path);
    return it != list.end() && it->connected && !it->connecting;
  }));
  {
    std::optional<std::pair<std::string, sdbus::Result<>>> stopReply;
    {
      const std::scoped_lock lock(adapterMutex);
      stopReply.emplace(std::move(stopDiscoveryPending.front()));
      stopDiscoveryPending.erase(stopDiscoveryPending.begin());
    }
    stopReply->second.returnResults();
  }
  pump(100ms);
  TEST_CHECK(pendingCount() == 0);
  TEST_CHECK(!isConnecting(devices[1].path));

  // StopDiscovery early-abort when Adapter1 is removed mid-StopDiscovery clears connecting cleanly.
  TEST_CHECK(service.connect(devices[0].path));
  TEST_CHECK(isConnecting(devices[0].path));
  TEST_CHECK(pump(5s, [&] {
    const std::scoped_lock lock(adapterMutex);
    return stopDiscoveryPending.size() == 1;
  }));
  root->emitSignal("InterfacesRemoved")
      .onInterface("org.freedesktop.DBus.ObjectManager")
      .withArguments(sdbus::ObjectPath{"/org/bluez/hci0"}, std::vector<std::string>{"org.bluez.Adapter1"});
  TEST_CHECK(pump(5s, [&] { return !service.state().adapterPresent && !isConnecting(devices[0].path); }));
  {
    std::optional<std::pair<std::string, sdbus::Result<>>> stopReply;
    {
      const std::scoped_lock lock(adapterMutex);
      stopReply.emplace(std::move(stopDiscoveryPending.front()));
      stopDiscoveryPending.erase(stopDiscoveryPending.begin());
    }
    stopReply->second.returnResults();
  }
  pump(100ms);
  TEST_CHECK(pendingCount() == 0);
  TEST_CHECK(!isConnecting(devices[0].path));

  // NameOwnerChanged: org.bluez vanishes -> state & devices cleared; org.bluez returns -> service & agent recover.
  BluetoothAgent agent(bus);
  connection->leaveEventLoop();
  devices = {};
  adapter.reset();
  root.reset();
  connection.reset();

  TEST_CHECK(pump(5s, [&] { return !service.state().adapterPresent && service.devices().empty(); }));

  std::mutex agentRegMutex;
  int registerAgentCalls = 0;
  int requestDefaultCalls = 0;
  auto connection2 = sdbus::createSessionBusConnection(sdbus::ServiceName{"org.bluez"});
  auto root2 = sdbus::createObject(*connection2, sdbus::ObjectPath{"/"});
  root2->addObjectManager();
  auto agentMgr2 = sdbus::createObject(*connection2, sdbus::ObjectPath{"/org/bluez"});
  agentMgr2
      ->addVTable(
          sdbus::registerMethod("RegisterAgent").implementedAs([&](const sdbus::ObjectPath&, const std::string&) {
            const std::scoped_lock lock(agentRegMutex);
            ++registerAgentCalls;
          }),
          sdbus::registerMethod("RequestDefaultAgent").implementedAs([&](const sdbus::ObjectPath&) {
            const std::scoped_lock lock(agentRegMutex);
            ++requestDefaultCalls;
          }),
          sdbus::registerMethod("UnregisterAgent").implementedAs([](const sdbus::ObjectPath&) {})
      )
      .forInterface("org.bluez.AgentManager1");
  auto adapter2 = sdbus::createObject(*connection2, sdbus::ObjectPath{"/org/bluez/hci0"});
  std::vector<std::pair<std::string, sdbus::Result<>>> stopPending2;
  adapter2
      ->addVTable(
          sdbus::registerProperty("Powered").withGetter([] { return true; }),
          sdbus::registerProperty("Discovering").withGetter([] { return true; }),
          sdbus::registerMethod("StopDiscovery").implementedAs([&](sdbus::Result<>&& result) {
            const std::scoped_lock lock(adapterMutex);
            stopPending2.emplace_back("StopDiscovery", std::move(result));
          })
      )
      .forInterface("org.bluez.Adapter1");
  auto dev2 = sdbus::createObject(*connection2, sdbus::ObjectPath{"/org/bluez/hci0/dev_x"});
  dev2->addVTable(
          sdbus::registerProperty("Address").withGetter([] { return std::string{"11:22:33:44:55:66"}; }),
          sdbus::registerProperty("Paired").withGetter([] { return true; }),
          sdbus::registerProperty("Trusted").withGetter([] { return true; }),
          sdbus::registerProperty("Connected").withGetter([] { return false; })
  ).forInterface("org.bluez.Device1");
  connection2->enterEventLoopAsync();

  TEST_CHECK(pump(5s, [&] {
    const std::scoped_lock lock(agentRegMutex);
    return service.state().adapterPresent
        && service.devices().size() == 1
        && registerAgentCalls >= 1
        && requestDefaultCalls >= 1;
  }));

  // Lifetime safety: destroying service while StopDiscovery -> Connect is in flight does not crash/UAF.
  TEST_CHECK(service.connect("/org/bluez/hci0/dev_x"));
  TEST_CHECK(pump(5s, [&] {
    const std::scoped_lock lock(adapterMutex);
    return stopPending2.size() == 1;
  }));
  servicePtr.reset();
  {
    std::optional<std::pair<std::string, sdbus::Result<>>> stopReply;
    {
      const std::scoped_lock lock(adapterMutex);
      stopReply.emplace(std::move(stopPending2.front()));
      stopPending2.erase(stopPending2.begin());
    }
    stopReply->second.returnResults();
  }
  pump(200ms);

  notify::setInstance(nullptr);
  connection2->leaveEventLoop();
}
