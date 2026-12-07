#include "core/timer_manager.h"
#include "dbus/bluetooth/bluetooth_service.h"
#include "dbus/system_bus.h"
#include "i18n/i18n_service.h"
#include "render/core/renderer.h"
#include "render/scene/input_area.h"
#include "shell/control_center/tabs/bluetooth_tab.h"
#include "shell/panel/panel_manager.h"
#include "tests/test_check.h"
#include "ui/controls/button.h"
#include "ui/controls/collapsible.h"
#include "ui/controls/flex.h"

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <linux/input-event-codes.h>
#include <map>
#include <memory>
#include <mutex>
#include <print>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

namespace {

  class StubRenderer final : public Renderer {
  public:
    TextMetrics measureText(
        std::string_view text, float fontSize, const TextFont&, float maxWidth, int maxLines, TextAlign, TextEllipsize,
        bool
    ) override {
      constexpr float kAdvance = 8.0F;
      const float natural = static_cast<float>(text.size()) * kAdvance;
      float width = natural;
      int lineCount = text.empty() ? 0 : 1;
      if (maxWidth > 0.0F && natural > maxWidth) {
        const float perLine = std::floor(maxWidth / kAdvance) * kAdvance;
        lineCount = perLine > 0.0F ? static_cast<int>(std::ceil(natural / perLine)) : 1;
        if (maxLines > 0) {
          lineCount = std::min(lineCount, maxLines);
        }
        width = maxWidth;
      }
      return TextMetrics{
          .width = width,
          .right = width,
          .bottom = fontSize * static_cast<float>(lineCount),
          .lineCount = lineCount,
      };
    }

    TextMetrics measureFont(float fontSize, const TextFont&) override { return TextMetrics{.bottom = fontSize}; }

    void measureTextCursorStops(
        std::string_view, float, const std::vector<std::size_t>&, std::vector<float>&, const TextFont&
    ) override {}

    void measureTextCursorStopsWrapped(
        std::string_view, float, const std::vector<std::size_t>&, float, std::vector<TextCursorStop>&, const TextFont&
    ) override {}

    TextMetrics measureGlyph(char32_t, float fontSize) override {
      return TextMetrics{
          .width = fontSize,
          .right = fontSize,
          .top = -fontSize * 0.8F,
          .bottom = fontSize * 0.2F,
      };
    }

    TextureManager& textureManager() override { std::abort(); }
    float renderScale() const noexcept override { return 1.0F; }
  };

  void collectButtons(Node* node, std::vector<Button*>& out) {
    if (node == nullptr || !node->visible()) {
      return;
    }
    if (auto* btn = dynamic_cast<Button*>(node)) {
      out.push_back(btn);
    }
    for (const auto& child : node->children()) {
      collectButtons(child.get(), out);
    }
  }

  void collectRows(Node* node, std::vector<Collapsible*>& out) {
    if (node == nullptr || !node->visible()) {
      return;
    }
    if (auto* row = dynamic_cast<Collapsible*>(node)) {
      out.push_back(row);
    }
    for (const auto& child : node->children()) {
      collectRows(child.get(), out);
    }
  }

  void pressButton(Button* btn) {
    TEST_CHECK(btn != nullptr);
    auto* area = btn->inputArea();
    TEST_CHECK(area != nullptr);
    TEST_CHECK(area->enabled());
    const float x = btn->width() * 0.5F;
    const float y = btn->height() * 0.5F;
    area->dispatchPress(x, y, BTN_LEFT, true, x, y, 1, 1);
  }

  void releaseButton(Button* btn) {
    TEST_CHECK(btn != nullptr);
    auto* area = btn->inputArea();
    TEST_CHECK(area != nullptr);
    const float x = btn->width() * 0.5F;
    const float y = btn->height() * 0.5F;
    area->dispatchPress(x, y, BTN_LEFT, false, x, y, 2, 2);
  }

  void clickButton(Button* btn) {
    pressButton(btn);
    releaseButton(btn);
  }

} // namespace

int main(int argc, char* argv[]) {
  if (argc != 2) {
    std::println(stderr, "bluetooth_tab_integration_test: expected assets directory");
    return 1;
  }
  ::setenv("NOCTALIA_APP_ASSETS_DIR", argv[1], 1);
  i18n::Service::instance().init("en");

  using Props = std::map<std::string, sdbus::Variant>;
  auto connection = sdbus::createSessionBusConnection(sdbus::ServiceName{"org.bluez"});
  auto root = sdbus::createObject(*connection, sdbus::ObjectPath{"/"});
  root->addObjectManager();

  std::mutex callMutex;
  std::vector<std::string> callOrder;
  bool discovering = false;

  auto adapter = sdbus::createObject(*connection, sdbus::ObjectPath{"/org/bluez/hci0"});
  adapter
      ->addVTable(
          sdbus::registerProperty("Powered").withGetter([] { return true; }),
          sdbus::registerProperty("Discoverable").withGetter([] { return false; }),
          sdbus::registerProperty("Pairable").withGetter([] { return true; }),
          sdbus::registerProperty("Discovering").withGetter([&] {
            const std::scoped_lock lock(callMutex);
            return discovering;
          }),
          sdbus::registerMethod("StartDiscovery").implementedAs([&] {
            const std::scoped_lock lock(callMutex);
            callOrder.emplace_back("StartDiscovery");
          }),
          sdbus::registerMethod("StopDiscovery").implementedAs([&] {
            const std::scoped_lock lock(callMutex);
            discovering = false;
            callOrder.emplace_back("StopDiscovery");
          })
      )
      .forInterface("org.bluez.Adapter1");

  bool pairedFailNextConnect = false;

  const sdbus::ObjectPath pairedPath{"/org/bluez/hci0/dev_6C_12_70_1E_F8_90"};
  auto pairedDevice = sdbus::createObject(*connection, pairedPath);
  pairedDevice
      ->addVTable(
          sdbus::registerProperty("Address").withGetter([] { return std::string{"6C:12:70:1E:F8:90"}; }),
          sdbus::registerProperty("Alias").withGetter([] { return std::string{"AirPods Pro 2"}; }),
          sdbus::registerProperty("Paired").withGetter([] { return true; }),
          sdbus::registerProperty("Trusted").withGetter([] { return true; }),
          sdbus::registerProperty("Connected").withGetter([] { return false; }),
          sdbus::registerMethod("Connect").implementedAs([&] {
            const std::scoped_lock lock(callMutex);
            callOrder.emplace_back("Connect");
            if (pairedFailNextConnect) {
              throw sdbus::Error(sdbus::Error::Name{"org.bluez.Error.Failed"}, "Simulated connect failure");
            }
          })
      )
      .forInterface("org.bluez.Device1");

  const sdbus::ObjectPath availablePath{"/org/bluez/hci0/dev_04_68_74_9D_F5_04"};
  auto availableDevice = sdbus::createObject(*connection, availablePath);
  availableDevice
      ->addVTable(
          sdbus::registerProperty("Address").withGetter([] { return std::string{"04:68:74:9D:F5:04"}; }),
          sdbus::registerProperty("Alias").withGetter([] { return std::string{"Nearby Speaker"}; }),
          sdbus::registerProperty("Paired").withGetter([] { return false; }),
          sdbus::registerProperty("Trusted").withGetter([] { return false; }).withSetter([](bool) {}),
          sdbus::registerProperty("Connected").withGetter([] { return false; }),
          sdbus::registerMethod("Pair").implementedAs([&] {
            const std::scoped_lock lock(callMutex);
            callOrder.emplace_back("Pair");
          })
      )
      .forInterface("org.bluez.Device1");

  connection->enterEventLoopAsync();

  SystemBus bus;
  BluetoothService service(bus, nullptr);
  PanelManager panelManager;
  StubRenderer renderer;

  auto pump = [&](const std::function<bool()>& done) {
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (std::chrono::steady_clock::now() < deadline) {
      bus.processPendingEvents();
      TimerManager::instance().tick();
      if (done()) {
        return true;
      }
      std::this_thread::sleep_for(1ms);
    }
    return false;
  };

  TEST_CHECK(pump([&] { return service.hasStateSnapshot() && service.devices().size() == 2; }));

  auto tab = std::make_unique<BluetoothTab>(&service, nullptr);
  auto rootLayout = tab->create();
  tab->layout(renderer, 420.0F, 640.0F);

  std::vector<Button*> buttons;
  collectButtons(rootLayout.get(), buttons);
  // Layout order: [0] rescan (Ghost), [1] paired connect (Default), [2] paired forget (Ghost),
  // [3] available pair (Default).
  TEST_CHECK(buttons.size() == 4);
  Button* rescanBtn = buttons[0];
  Button* connectBtn = buttons[1];
  Button* pairBtn = buttons[3];

  // Case 1: Active discovery lease -> clicking Connect stops discovery BEFORE Device1.Connect.
  {
    const std::scoped_lock lock(callMutex);
    pairedFailNextConnect = true;
  }
  clickButton(rescanBtn);
  TEST_CHECK(pump([&] {
    const std::scoped_lock lock(callMutex);
    return callOrder == std::vector<std::string>{"StartDiscovery"};
  }));
  {
    const std::scoped_lock lock(callMutex);
    discovering = true;
  }
  adapter->emitSignal("PropertiesChanged")
      .onInterface("org.freedesktop.DBus.Properties")
      .withArguments(
          std::string{"org.bluez.Adapter1"}, Props{{"Discovering", sdbus::Variant{true}}}, std::vector<std::string>{}
      );
  TEST_CHECK(pump([&] { return service.state().discovering; }));
  tab->update(renderer);

  clickButton(connectBtn);
  TEST_CHECK(pump([&] {
    const std::scoped_lock lock(callMutex);
    return callOrder.size() == 3;
  }));
  TEST_CHECK(pump([&] { return !service.devices().front().connecting; }));
  {
    const std::scoped_lock lock(callMutex);
    TEST_CHECK((callOrder == std::vector<std::string>{"StartDiscovery", "StopDiscovery", "Connect"}));
    callOrder.clear();
  }
  adapter->emitSignal("PropertiesChanged")
      .onInterface("org.freedesktop.DBus.Properties")
      .withArguments(
          std::string{"org.bluez.Adapter1"}, Props{{"Discovering", sdbus::Variant{false}}}, std::vector<std::string>{}
      );
  TEST_CHECK(pump([&] { return !service.state().discovering; }));
  tab->update(renderer);
  buttons.clear();
  collectButtons(rootLayout.get(), buttons);
  TEST_CHECK(buttons.size() == 4);
  rescanBtn = buttons[0];
  connectBtn = buttons[1];
  pairBtn = buttons[3];

  // Case 2: Pending discovery lease (before Discovering=true arrives) -> clicking Pair stops discovery BEFORE Pair.
  clickButton(rescanBtn);
  TEST_CHECK(pump([&] {
    const std::scoped_lock lock(callMutex);
    return callOrder == std::vector<std::string>{"StartDiscovery"};
  }));
  clickButton(pairBtn);
  TEST_CHECK(pump([&] {
    const std::scoped_lock lock(callMutex);
    return callOrder.size() == 3;
  }));
  {
    const std::scoped_lock lock(callMutex);
    TEST_CHECK((callOrder == std::vector<std::string>{"StartDiscovery", "StopDiscovery", "Pair"}));
    callOrder.clear();
  }

  // Case 3: Available churn preserves Paired row pointer & mid-click press, and handles empty<->non-empty transitions.
  {
    const std::scoped_lock lock(callMutex);
    pairedFailNextConnect = false;
  }
  std::vector<Collapsible*> rows;
  collectRows(rootLayout.get(), rows);
  TEST_CHECK(rows.size() == 2);
  Collapsible* const pairedRowBefore = rows[0];
  Button* const pairedConnectBtnBefore = connectBtn;

  // Wait past kAvailableRebuildInterval (2000ms) so the Available churn rebuild runs immediately.
  std::this_thread::sleep_for(2100ms);

  // Hold mouse button down on Paired row's Connect button while an Available device appears.
  pressButton(pairedConnectBtnBefore);

  const sdbus::ObjectPath extraAvailablePath{"/org/bluez/hci0/dev_11_22_33_44_55_66"};
  auto extraAvailableDevice = sdbus::createObject(*connection, extraAvailablePath);
  extraAvailableDevice
      ->addVTable(
          sdbus::registerProperty("Address").withGetter([] { return std::string{"11:22:33:44:55:66"}; }),
          sdbus::registerProperty("Alias").withGetter([] { return std::string{"Second Available"}; }),
          sdbus::registerProperty("Paired").withGetter([] { return false; }),
          sdbus::registerProperty("Trusted").withGetter([] { return false; }),
          sdbus::registerProperty("Connected").withGetter([] { return false; })
      )
      .forInterface("org.bluez.Device1");
  std::map<std::string, Props> extraIfaces;
  extraIfaces.emplace(
      "org.bluez.Device1",
      Props{
          {"Address", sdbus::Variant{std::string{"11:22:33:44:55:66"}}},
          {"Alias", sdbus::Variant{std::string{"Second Available"}}},
          {"Paired", sdbus::Variant{false}},
          {"Trusted", sdbus::Variant{false}},
          {"Connected", sdbus::Variant{false}},
      }
  );
  root->emitSignal("InterfacesAdded")
      .onInterface("org.freedesktop.DBus.ObjectManager")
      .withArguments(extraAvailablePath, extraIfaces);
  TEST_CHECK(pump([&] { return service.devices().size() == 3; }));
  tab->update(renderer);

  buttons.clear();
  collectButtons(rootLayout.get(), buttons);
  rows.clear();
  collectRows(rootLayout.get(), rows);
  TEST_CHECK(buttons.size() == 5);
  TEST_CHECK(rows.size() == 3);
  TEST_CHECK(rows[0] == pairedRowBefore);
  TEST_CHECK(buttons[1] == pairedConnectBtnBefore);

  // Release click on the preserved button -> Connect fires as expected.
  releaseButton(pairedConnectBtnBefore);
  TEST_CHECK(pump([&] {
    const std::scoped_lock lock(callMutex);
    return callOrder == std::vector<std::string>{"Connect"};
  }));
  TEST_CHECK(pump([&] { return !service.devices().front().connecting; }));
  {
    const std::scoped_lock lock(callMutex);
    callOrder.clear();
  }
  tab->update(renderer);

  // Available -> empty while Paired stays present.
  std::this_thread::sleep_for(2100ms);
  root->emitSignal("InterfacesRemoved")
      .onInterface("org.freedesktop.DBus.ObjectManager")
      .withArguments(availablePath, std::vector<std::string>{"org.bluez.Device1"});
  root->emitSignal("InterfacesRemoved")
      .onInterface("org.freedesktop.DBus.ObjectManager")
      .withArguments(extraAvailablePath, std::vector<std::string>{"org.bluez.Device1"});
  TEST_CHECK(pump([&] { return service.devices().size() == 1; }));
  tab->update(renderer);

  buttons.clear();
  collectButtons(rootLayout.get(), buttons);
  rows.clear();
  collectRows(rootLayout.get(), rows);
  TEST_CHECK(buttons.size() == 3);
  TEST_CHECK(rows.size() == 1);
  TEST_CHECK(rows[0] == pairedRowBefore);
  TEST_CHECK(buttons[1] == pairedConnectBtnBefore);

  // Empty device list <-> Available non-empty with no Paired/Connected devices.
  root->emitSignal("InterfacesRemoved")
      .onInterface("org.freedesktop.DBus.ObjectManager")
      .withArguments(pairedPath, std::vector<std::string>{"org.bluez.Device1"});
  TEST_CHECK(pump([&] { return service.devices().empty(); }));
  tab->update(renderer);
  buttons.clear();
  collectButtons(rootLayout.get(), buttons);
  TEST_CHECK(buttons.size() == 1);

  std::this_thread::sleep_for(2100ms);
  root->emitSignal("InterfacesAdded")
      .onInterface("org.freedesktop.DBus.ObjectManager")
      .withArguments(extraAvailablePath, extraIfaces);
  TEST_CHECK(pump([&] { return service.devices().size() == 1; }));
  tab->update(renderer);
  buttons.clear();
  collectButtons(rootLayout.get(), buttons);
  TEST_CHECK(buttons.size() == 2);

  std::this_thread::sleep_for(2100ms);
  root->emitSignal("InterfacesRemoved")
      .onInterface("org.freedesktop.DBus.ObjectManager")
      .withArguments(extraAvailablePath, std::vector<std::string>{"org.bluez.Device1"});
  TEST_CHECK(pump([&] { return service.devices().empty(); }));
  tab->update(renderer);
  // Second update verifies m_deviceRows has no dangling pointers after Available -> empty.
  tab->update(renderer);
  buttons.clear();
  collectButtons(rootLayout.get(), buttons);
  TEST_CHECK(buttons.size() == 1);

  // Restore Paired device for lifetime safety check below.
  std::map<std::string, Props> pairedIfaces;
  pairedIfaces.emplace(
      "org.bluez.Device1",
      Props{
          {"Address", sdbus::Variant{std::string{"6C:12:70:1E:F8:90"}}},
          {"Alias", sdbus::Variant{std::string{"AirPods Pro 2"}}},
          {"Paired", sdbus::Variant{true}},
          {"Trusted", sdbus::Variant{true}},
          {"Connected", sdbus::Variant{false}},
      }
  );
  root->emitSignal("InterfacesAdded")
      .onInterface("org.freedesktop.DBus.ObjectManager")
      .withArguments(pairedPath, pairedIfaces);
  TEST_CHECK(pump([&] { return service.devices().size() == 1; }));
  tab->update(renderer);
  buttons.clear();
  collectButtons(rootLayout.get(), buttons);
  TEST_CHECK(buttons.size() == 3);
  rescanBtn = buttons[0];
  connectBtn = buttons[1];

  // Case 4: Lifetime safety — destroying BluetoothTab before a surviving row button fires does not UAF.
  clickButton(rescanBtn);
  TEST_CHECK(pump([&] {
    const std::scoped_lock lock(callMutex);
    return callOrder == std::vector<std::string>{"StartDiscovery"};
  }));
  tab.reset();
  clickButton(connectBtn);
  TEST_CHECK(pump([&] {
    const std::scoped_lock lock(callMutex);
    return callOrder == std::vector<std::string>{"StartDiscovery", "Connect"};
  }));

  rootLayout.reset();
  connection->leaveEventLoop();
  return 0;
}
