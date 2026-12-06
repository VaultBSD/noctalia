#include "dbus/bluetooth/bluetooth_service.h"
#include "dbus/system_bus.h"
#include "tests/test_check.h"

#include <chrono>
#include <functional>
#include <map>
#include <mutex>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace std::chrono_literals;

int main() {
  using Props = std::map<std::string, sdbus::Variant>;
  auto connection = sdbus::createSessionBusConnection(sdbus::ServiceName{"org.bluez"});
  auto root = sdbus::createObject(*connection, sdbus::ObjectPath{"/"});
  root->addObjectManager();

  auto adapter = sdbus::createObject(*connection, sdbus::ObjectPath{"/org/bluez/hci0"});
  // Omit optional BlueZ Adapter1 properties (PowerState, Alias) to verify bsdbluezd tolerance.
  adapter
      ->addVTable(
          sdbus::registerProperty("Powered").withGetter([] { return true; }),
          sdbus::registerProperty("Discoverable").withGetter([] { return false; }),
          sdbus::registerProperty("Pairable").withGetter([] { return true; }),
          sdbus::registerProperty("Discovering").withGetter([] { return false; })
      )
      .forInterface("org.bluez.Adapter1");

  const sdbus::ObjectPath devicePath{"/org/bluez/hci0/dev_AA_BB_CC_DD_EE_FF"};
  auto device = sdbus::createObject(*connection, devicePath);
  // Omit optional BlueZ Device1 properties (Alias, Icon, Class, RSSI) and Battery1.
  device
      ->addVTable(
          sdbus::registerProperty("Address").withGetter([] { return std::string{"AA:BB:CC:DD:EE:FF"}; }),
          sdbus::registerProperty("Paired").withGetter([] { return true; }),
          sdbus::registerProperty("Trusted").withGetter([] { return true; }),
          sdbus::registerProperty("Connected").withGetter([] { return true; })
      )
      .forInterface("org.bluez.Device1");

  struct AudioMockState {
    std::mutex mutex;
    std::vector<std::string> availableProfiles{"a2dp_sink", "hfp_hf", "off"};
    std::string activeProfile = "a2dp_sink";
    std::vector<std::string> availableCodecs{"aac", "sbc"};
    std::string activeCodec = "aac";
    std::string audioQuality = "high";
    std::string dspDevice = "/dev/dsp.bta2dp";
    std::uint32_t sampleRate = 48000;
    std::uint8_t channels = 2;
    std::vector<std::string> profileCalls;
    std::vector<std::pair<std::string, std::string>> codecCalls;
    bool failNextProfile = false;
    bool failNextCodec = false;
  } audioState;

  device
      ->addVTable(
          sdbus::registerProperty("AvailableProfiles").withGetter([&] {
            const std::scoped_lock lock(audioState.mutex);
            return audioState.availableProfiles;
          }),
          sdbus::registerProperty("ActiveProfile").withGetter([&] {
            const std::scoped_lock lock(audioState.mutex);
            return audioState.activeProfile;
          }),
          sdbus::registerProperty("AvailableCodecs").withGetter([&] {
            const std::scoped_lock lock(audioState.mutex);
            return audioState.availableCodecs;
          }),
          sdbus::registerProperty("ActiveCodec").withGetter([&] {
            const std::scoped_lock lock(audioState.mutex);
            return audioState.activeCodec;
          }),
          sdbus::registerProperty("AudioQuality").withGetter([&] {
            const std::scoped_lock lock(audioState.mutex);
            return audioState.audioQuality;
          }),
          sdbus::registerProperty("DspDevice").withGetter([&] {
            const std::scoped_lock lock(audioState.mutex);
            return audioState.dspDevice;
          }),
          sdbus::registerProperty("SampleRate").withGetter([&] {
            const std::scoped_lock lock(audioState.mutex);
            return audioState.sampleRate;
          }),
          sdbus::registerProperty("Channels").withGetter([&] {
            const std::scoped_lock lock(audioState.mutex);
            return audioState.channels;
          }),
          sdbus::registerMethod("SetProfile").implementedAs([&](const std::string& profile) {
            const std::scoped_lock lock(audioState.mutex);
            audioState.profileCalls.push_back(profile);
            if (audioState.failNextProfile) {
              audioState.failNextProfile = false;
              throw sdbus::Error(sdbus::Error::Name{"org.bluez.Error.Failed"}, "Profile failure");
            }
            audioState.activeProfile = profile;
          }),
          sdbus::registerMethod("SetCodec").implementedAs([&](const std::string& codec, const std::string& quality) {
            const std::scoped_lock lock(audioState.mutex);
            audioState.codecCalls.emplace_back(codec, quality);
            if (audioState.failNextCodec) {
              audioState.failNextCodec = false;
              throw sdbus::Error(sdbus::Error::Name{"org.bluez.Error.Failed"}, "Codec failure");
            }
            audioState.activeCodec = codec;
            audioState.audioQuality = quality;
          })
      )
      .forInterface("org.vaultbsd.bsdbluezd.Audio1");

  connection->enterEventLoopAsync();

  SystemBus bus;
  noctalia::platform::ServiceShell<BluezBluetoothImpl> service(bus, nullptr);
  int devicesCallbacks = 0;
  service.setDevicesCallback([&](const std::vector<BluetoothDeviceInfo>&) { ++devicesCallbacks; });

  auto wait = [&](const std::function<bool()>& ready) {
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (!ready() && std::chrono::steady_clock::now() < deadline) {
      bus.processPendingEvents();
      std::this_thread::sleep_for(1ms);
    }
    TEST_CHECK(ready());
  };

  wait([&] { return service.hasStateSnapshot() && service.devices().size() == 1; });

  {
    const auto& dev = service.devices().front();
    TEST_CHECK(dev.address == "AA:BB:CC:DD:EE:FF");
    TEST_CHECK(dev.alias == "AA:BB:CC:DD:EE:FF");
    TEST_CHECK(dev.connected);
    TEST_CHECK((dev.availableAudioProfiles == std::vector<std::string>{"a2dp_sink", "hfp_hf", "off"}));
    TEST_CHECK(dev.activeAudioProfile == "a2dp_sink");
    TEST_CHECK((dev.availableAudioCodecs == std::vector<std::string>{"aac", "sbc"}));
    TEST_CHECK(dev.activeAudioCodec == "aac");
    TEST_CHECK(dev.audioQuality == "high");
    TEST_CHECK(dev.audioDspDevice == "/dev/dsp.bta2dp");
    TEST_CHECK(dev.audioSampleRate == 48000U);
    TEST_CHECK(dev.audioChannels == 2U);
  }

  // Switch profile via SetProfile and verify PropertiesChanged updates BluetoothDeviceInfo.
  TEST_CHECK(service.setAudioProfile(devicePath, "hfp_hf"));
  wait([&] {
    const std::scoped_lock lock(audioState.mutex);
    return audioState.profileCalls.size() == 1 && audioState.profileCalls[0] == "hfp_hf";
  });
  device->emitSignal("PropertiesChanged")
      .onInterface("org.freedesktop.DBus.Properties")
      .withArguments(
          std::string{"org.vaultbsd.bsdbluezd.Audio1"},
          Props{
              {"ActiveProfile", sdbus::Variant{std::string{"hfp_hf"}}},
              {"AvailableCodecs", sdbus::Variant{std::vector<std::string>{"msbc", "cvsd"}}},
              {"ActiveCodec", sdbus::Variant{std::string{"msbc"}}},
              {"DspDevice", sdbus::Variant{std::string{"/dev/dsp.bthfp"}}},
              {"SampleRate", sdbus::Variant{std::uint32_t{16000}}},
              {"Channels", sdbus::Variant{std::uint8_t{1}}},
          },
          std::vector<std::string>{}
      );
  wait([&] {
    const auto& dev = service.devices().front();
    return dev.activeAudioProfile == "hfp_hf"
        && dev.activeAudioCodec == "msbc"
        && dev.audioSampleRate == 16000U
        && dev.audioChannels == 1U;
  });

  // Switch codec via SetCodec and verify before/after codec switch callbacks + PropertiesChanged order.
  std::vector<std::string> codecHookEvents;
  std::size_t expectedCodecCallsBefore = 0U;
  service.setBeforeAudioCodecSwitchCallback([&](const BluetoothDeviceInfo& dev) {
    const std::scoped_lock lock(audioState.mutex);
    TEST_CHECK(audioState.codecCalls.size() == expectedCodecCallsBefore);
    TEST_CHECK(dev.path == devicePath);
    codecHookEvents.push_back("before:" + dev.activeAudioCodec);
  });
  service.setAfterAudioCodecSwitchCallback([&](const BluetoothDeviceInfo& dev, bool ok) {
    const std::scoped_lock lock(audioState.mutex);
    TEST_CHECK(dev.path == devicePath);
    codecHookEvents.push_back(std::string(ok ? "after-ok:" : "after-err:") + dev.activeAudioCodec);
  });
  TEST_CHECK(service.setAudioCodec(devicePath, "cvsd", "medium"));
  wait([&] {
    const std::scoped_lock lock(audioState.mutex);
    return audioState.codecCalls.size() == 1
        && audioState.codecCalls[0] == std::pair<std::string, std::string>{"cvsd", "medium"}
    && codecHookEvents.size() == 2;
  });
  TEST_CHECK((codecHookEvents == std::vector<std::string>{"before:msbc", "after-ok:msbc"}));
  device->emitSignal("PropertiesChanged")
      .onInterface("org.freedesktop.DBus.Properties")
      .withArguments(
          std::string{"org.vaultbsd.bsdbluezd.Audio1"},
          Props{
              {"ActiveCodec", sdbus::Variant{std::string{"cvsd"}}},
              {"AudioQuality", sdbus::Variant{std::string{"medium"}}},
              {"SampleRate", sdbus::Variant{std::uint32_t{8000}}},
          },
          std::vector<std::string>{}
      );
  wait([&] {
    const auto& dev = service.devices().front();
    return dev.activeAudioCodec == "cvsd" && dev.audioQuality == "medium" && dev.audioSampleRate == 8000U;
  });

  // Synchronous dispatch rejection for invalid inputs/paths.
  TEST_CHECK(!service.setAudioProfile("/org/bluez/hci0/nonexistent", "off"));
  TEST_CHECK(!service.setAudioProfile(devicePath, ""));
  TEST_CHECK(!service.setAudioCodec("/org/bluez/hci0/nonexistent", "aac", "high"));
  TEST_CHECK(!service.setAudioCodec(devicePath, "", "high"));
  TEST_CHECK(service.audioControlFailureCount() == 0U);

  // Failed SetProfile emits devicesCallback and increments audioControlFailureCount so UI can snap back.
  {
    const std::scoped_lock lock(audioState.mutex);
    audioState.failNextProfile = true;
  }
  const int beforeFailCallbacks = devicesCallbacks;
  TEST_CHECK(service.setAudioProfile(devicePath, "off"));
  wait([&] { return devicesCallbacks > beforeFailCallbacks; });
  TEST_CHECK(service.devices().front().activeAudioProfile == "hfp_hf");
  TEST_CHECK(service.audioControlFailureCount() == 1U);

  // Failed SetCodec emits devicesCallback and increments audioControlFailureCount so UI can snap back.
  {
    const std::scoped_lock lock(audioState.mutex);
    audioState.failNextCodec = true;
  }
  const int beforeCodecFailCallbacks = devicesCallbacks;
  codecHookEvents.clear();
  expectedCodecCallsBefore = 1U;
  TEST_CHECK(service.setAudioCodec(devicePath, "msbc", "high"));
  wait([&] { return devicesCallbacks > beforeCodecFailCallbacks; });
  TEST_CHECK(service.devices().front().activeAudioCodec == "cvsd");
  TEST_CHECK(service.audioControlFailureCount() == 2U);
  TEST_CHECK((codecHookEvents == std::vector<std::string>{"before:cvsd", "after-err:cvsd"}));
  service.setBeforeAudioCodecSwitchCallback({});
  service.setAfterAudioCodecSwitchCallback({});

  // InterfacesRemoved for Audio1 clears audio properties while keeping the device.
  root->emitSignal("InterfacesRemoved")
      .onInterface("org.freedesktop.DBus.ObjectManager")
      .withArguments(devicePath, std::vector<std::string>{"org.vaultbsd.bsdbluezd.Audio1"});
  wait([&] { return service.devices().size() == 1 && service.devices().front().availableAudioProfiles.empty(); });
  {
    const auto& dev = service.devices().front();
    TEST_CHECK(dev.activeAudioProfile.empty());
    TEST_CHECK(dev.availableAudioCodecs.empty());
    TEST_CHECK(dev.activeAudioCodec.empty());
    TEST_CHECK(dev.audioQuality.empty());
    TEST_CHECK(dev.audioDspDevice.empty());
    TEST_CHECK(dev.audioSampleRate == 0U);
    TEST_CHECK(dev.audioChannels == 0U);
  }

  // InterfacesAdded restores Audio1 dynamically.
  std::map<std::string, Props> addedIfaces;
  addedIfaces.emplace(
      "org.vaultbsd.bsdbluezd.Audio1",
      Props{
          {"AvailableProfiles", sdbus::Variant{std::vector<std::string>{"a2dp_sink", "off"}}},
          {"ActiveProfile", sdbus::Variant{std::string{"a2dp_sink"}}},
          {"AvailableCodecs", sdbus::Variant{std::vector<std::string>{"aac", "sbc"}}},
          {"ActiveCodec", sdbus::Variant{std::string{"sbc"}}},
          {"AudioQuality", sdbus::Variant{std::string{"high"}}},
          {"DspDevice", sdbus::Variant{std::string{"/dev/dsp.bta2dp"}}},
          {"SampleRate", sdbus::Variant{std::uint32_t{44100}}},
          {"Channels", sdbus::Variant{std::uint8_t{2}}},
      }
  );
  root->emitSignal("InterfacesAdded")
      .onInterface("org.freedesktop.DBus.ObjectManager")
      .withArguments(devicePath, addedIfaces);
  wait([&] {
    const auto& dev = service.devices().front();
    return dev.activeAudioProfile == "a2dp_sink" && dev.activeAudioCodec == "sbc" && dev.audioSampleRate == 44100U;
  });

  connection->leaveEventLoop();
  return 0;
}
