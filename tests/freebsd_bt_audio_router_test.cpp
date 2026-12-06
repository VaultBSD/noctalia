#include "platform/freebsd/freebsd_bt_audio_router.h"
#include "tests/test_check.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

  using freebsd_bt_audio::PulseModuleInfo;
  using freebsd_bt_audio::PulseNodeInfo;
  using freebsd_bt_audio::PulseSnapshot;
  using freebsd_bt_audio::PulseStreamInfo;

  BluetoothDeviceInfo makeBtDevice(
      std::string profile, std::string dspDevice, std::uint32_t sampleRate = 48000U, std::uint8_t channels = 2U,
      std::string alias = "AirPods Pro 2", bool connected = true
  ) {
    BluetoothDeviceInfo dev;
    dev.path = "/org/bluez/hci0/dev_6C_12_70_1E_F8_90";
    dev.address = "6C:12:70:1E:F8:90";
    dev.alias = std::move(alias);
    dev.kind = BluetoothDeviceKind::Headset;
    dev.paired = true;
    dev.trusted = true;
    dev.connected = connected;
    dev.availableAudioProfiles = {"a2dp_sink", "hfp_hf", "off"};
    dev.activeAudioProfile = std::move(profile);
    dev.availableAudioCodecs = {"aac", "sbc"};
    dev.activeAudioCodec = "aac";
    dev.audioQuality = "high";
    dev.audioDspDevice = std::move(dspDevice);
    dev.audioSampleRate = sampleRate;
    dev.audioChannels = channels;
    return dev;
  }

  struct MockPulseHarness {
    PulseSnapshot snap;
    std::vector<std::vector<std::string>> commands;
    std::vector<std::pair<std::chrono::milliseconds, std::function<void()>>> timers;
    int timerCancels = 0;
    int topologyNotifications = 0;
    bool dspAccessible = true;
    std::uint32_t nextModuleIdx = 25U;
    std::uint32_t nextSinkIdx = 11U;
    std::uint32_t nextSourceIdx = 18U;

    MockPulseHarness() {
      snap.available = true;
      snap.defaultSinkName = "oss_output.dsp3";
      snap.defaultSourceName = "oss_input.dsp3";
      snap.sinks = {
          {.index = 3U, .name = "oss_output.dsp3"},
      };
      snap.sources = {
          {.index = 3U, .name = "oss_input.dsp3", .isMonitor = false},
          {.index = 4U, .name = "oss_output.dsp3.monitor", .isMonitor = true},
      };
      snap.sinkInputs = {
          {.index = 7U, .targetIndex = 3U, .hasTargetIndex = true},
      };
    }

    FreebsdBluetoothAudioOps ops() {
      return FreebsdBluetoothAudioOps{
          .queryPulse = [this] { return snap; },
          .runPactl = [this](const std::vector<std::string>& args) { return handleCommand(args); },
          .checkDeviceAccessible = [this](const std::string&) { return dspAccessible; },
          .scheduleTimer = [this](
                               std::chrono::milliseconds delay, std::function<void()> cb
                           ) { timers.emplace_back(delay, std::move(cb)); },
          .cancelTimer = [this] { ++timerCancels; },
          .onTopologyChanged = [this] { ++topologyNotifications; },
      };
    }

    bool handleCommand(const std::vector<std::string>& args) {
      commands.push_back(args);
      if (args.size() < 2U || args[0] != "pactl") {
        return false;
      }
      const std::string& subcmd = args[1];
      if (subcmd == "load-module" && args.size() >= 3U && args[2] == "module-oss") {
        std::string argStr;
        for (std::size_t i = 3U; i < args.size(); ++i) {
          if (!argStr.empty()) {
            argStr.push_back(' ');
          }
          argStr += args[i];
        }
        PulseModuleInfo mod;
        mod.index = nextModuleIdx++;
        mod.name = "module-oss";
        mod.argument = argStr;
        mod.parsedOssArgs = freebsd_bt_audio::parseOssModuleArgs(argStr);
        snap.modules.push_back(mod);
        if (!mod.parsedOssArgs.sinkName.empty()) {
          snap.sinks.push_back({.index = nextSinkIdx++, .name = mod.parsedOssArgs.sinkName});
        }
        if (!mod.parsedOssArgs.sourceName.empty()) {
          snap.sources.push_back({.index = nextSourceIdx++, .name = mod.parsedOssArgs.sourceName, .isMonitor = false});
        }
        return true;
      }
      if (subcmd == "unload-module" && args.size() >= 3U) {
        const auto targetIdx = static_cast<std::uint32_t>(std::stoul(args[2]));
        for (auto it = snap.modules.begin(); it != snap.modules.end(); ++it) {
          if (it->index == targetIdx) {
            if (!it->parsedOssArgs.sinkName.empty()) {
              std::erase_if(snap.sinks, [&](const PulseNodeInfo& n) { return n.name == it->parsedOssArgs.sinkName; });
            }
            if (!it->parsedOssArgs.sourceName.empty()) {
              std::erase_if(snap.sources, [&](const PulseNodeInfo& n) {
                return n.name == it->parsedOssArgs.sourceName;
              });
            }
            snap.modules.erase(it);
            return true;
          }
        }
        return false;
      }
      if (subcmd == "set-default-sink" && args.size() >= 3U) {
        snap.defaultSinkName = args[2];
        return true;
      }
      if (subcmd == "set-default-source" && args.size() >= 3U) {
        snap.defaultSourceName = args[2];
        return true;
      }
      if (subcmd == "move-sink-input" && args.size() >= 4U) {
        const auto streamIdx = static_cast<std::uint32_t>(std::stoul(args[2]));
        std::optional<std::uint32_t> sinkIdx;
        for (const auto& s : snap.sinks) {
          if (s.name == args[3]) {
            sinkIdx = s.index;
            break;
          }
        }
        if (!sinkIdx.has_value()) {
          return false;
        }
        for (auto& si : snap.sinkInputs) {
          if (si.index == streamIdx) {
            si.targetIndex = *sinkIdx;
            si.hasTargetIndex = true;
          }
        }
        return true;
      }
      if (subcmd == "move-source-output" && args.size() >= 4U) {
        const auto streamIdx = static_cast<std::uint32_t>(std::stoul(args[2]));
        std::optional<std::uint32_t> sourceIdx;
        for (const auto& s : snap.sources) {
          if (s.name == args[3]) {
            sourceIdx = s.index;
            break;
          }
        }
        if (!sourceIdx.has_value()) {
          return false;
        }
        for (auto& so : snap.sourceOutputs) {
          if (so.index == streamIdx) {
            so.targetIndex = *sourceIdx;
            so.hasTargetIndex = true;
          }
        }
        return true;
      }
      return false;
    }

    bool fireLatestTimer() {
      if (timers.empty()) {
        return false;
      }
      auto cb = std::move(timers.back().second);
      timers.pop_back();
      cb();
      return true;
    }
  };

  void testSanitizeAndPathValidation() {
    TEST_CHECK(freebsd_bt_audio::sanitizePulseDescription("AirPods Pro 2") == "AirPods Pro 2");
    TEST_CHECK(freebsd_bt_audio::sanitizePulseDescription("Vasyl's AirPods") == "Vasyl s AirPods");
    TEST_CHECK(freebsd_bt_audio::sanitizePulseDescription(R"(Studio "Pro"\Headset)") == "Studio Pro Headset");
    TEST_CHECK(freebsd_bt_audio::sanitizePulseDescription("  Bad\nName\t\r") == "Bad Name");
    TEST_CHECK(freebsd_bt_audio::sanitizePulseDescription(" '\"\\ ") == "Bluetooth Audio");
    TEST_CHECK(freebsd_bt_audio::sanitizePulseDescription("") == "Bluetooth Audio");

    TEST_CHECK(freebsd_bt_audio::isValidOssDevicePath("/dev/dsp.bta2dp"));
    TEST_CHECK(freebsd_bt_audio::isValidOssDevicePath("/dev/dsp.bthfp"));
    TEST_CHECK(!freebsd_bt_audio::isValidOssDevicePath(""));
    TEST_CHECK(!freebsd_bt_audio::isValidOssDevicePath("/dev/"));
    TEST_CHECK(!freebsd_bt_audio::isValidOssDevicePath("/tmp/dsp.bta2dp"));
    TEST_CHECK(!freebsd_bt_audio::isValidOssDevicePath("/dev/dsp bad"));
    TEST_CHECK(!freebsd_bt_audio::isValidOssDevicePath("/dev/dsp\"bad"));
  }

  void testModuleParsingAndMatching() {
    const auto a2dpArgs = freebsd_bt_audio::parseOssModuleArgs(
        R"(device=/dev/dsp.bta2dp sink_name=bsdbluez_headset record=0 rate=48000 channels=2 sink_properties=device.description="AirPods Pro 2")"
    );
    TEST_CHECK(a2dpArgs.device == "/dev/dsp.bta2dp");
    TEST_CHECK(a2dpArgs.sinkName == "bsdbluez_headset");
    TEST_CHECK(a2dpArgs.sourceName.empty());
    TEST_CHECK(a2dpArgs.record == "0");
    TEST_CHECK(a2dpArgs.rate == "48000");
    TEST_CHECK(a2dpArgs.channels == "2");
    TEST_CHECK(a2dpArgs.sinkProperties == R"(device.description="AirPods Pro 2")");

    const auto hfpArgs = freebsd_bt_audio::parseOssModuleArgs(
        "device='/dev/dsp.bthfp' sink_name=bsdbluez_headset source_name=bsdbluez_headset_mic rate=16000 channels=1"
    );
    TEST_CHECK(hfpArgs.device == "/dev/dsp.bthfp");
    TEST_CHECK(hfpArgs.sinkName == "bsdbluez_headset");
    TEST_CHECK(hfpArgs.sourceName == "bsdbluez_headset_mic");
    TEST_CHECK(hfpArgs.record.empty());

    constexpr std::string_view kModulesJson = R"JSON([
      {"index": 4, "name": "module-devd-detect", "argument": ""},
      {"index": 25, "name": "module-oss", "argument": "device=/dev/dsp.bta2dp sink_name=bsdbluez_headset record=0 rate=48000 channels=2"}
    ])JSON";
    const auto jsonMods = freebsd_bt_audio::parsePulseModulesJson(kModulesJson);
    TEST_CHECK(jsonMods.size() == 2U);
    TEST_CHECK(!freebsd_bt_audio::isBsdBluezModule(jsonMods[0]));
    TEST_CHECK(freebsd_bt_audio::isBsdBluezModule(jsonMods[1]));
    TEST_CHECK(freebsd_bt_audio::moduleMatchesTarget(jsonMods[1], "a2dp_sink", "/dev/dsp.bta2dp"));
    TEST_CHECK(!freebsd_bt_audio::moduleMatchesTarget(jsonMods[1], "hfp_hf", "/dev/dsp.bta2dp"));
    TEST_CHECK(!freebsd_bt_audio::moduleMatchesTarget(jsonMods[1], "a2dp_sink", "/dev/dsp.bthfp"));

    constexpr std::string_view kModulesShort =
        "4\tmodule-devd-detect\t\n29\tmodule-oss\tdevice=/dev/dsp.bthfp sink_name=bsdbluez_headset "
        "source_name=bsdbluez_headset_mic rate=16000 channels=1 sink_properties='device.description=\"AirPods Pro "
        "2\"'\n";
    const auto shortMods = freebsd_bt_audio::parsePulseModulesShort(kModulesShort);
    TEST_CHECK(shortMods.size() == 2U);
    TEST_CHECK(shortMods[1].index == 29U);
    TEST_CHECK(freebsd_bt_audio::isBsdBluezModule(shortMods[1]));
    TEST_CHECK(shortMods[1].parsedOssArgs.sinkProperties == R"(device.description="AirPods Pro 2")");
    TEST_CHECK(freebsd_bt_audio::moduleMatchesTarget(shortMods[1], "hfp_hf", "/dev/dsp.bthfp"));
    TEST_CHECK(!freebsd_bt_audio::moduleMatchesTarget(shortMods[1], "a2dp_sink", "/dev/dsp.bthfp"));

    const auto parsedSnap = freebsd_bt_audio::parsePulseSnapshot(
        R"({"default_sink_name": "bsdbluez_headset", "default_source_name": "oss_input.dsp3"})", kModulesJson, true,
        R"([{"index": 3, "name": "oss_output.dsp3"}, {"index": 11, "name": "bsdbluez_headset"}])",
        R"([{"index": 3, "name": "oss_input.dsp3"}, {"index": 4, "name": "oss_output.dsp3.monitor", "properties": {"device.class": "monitor"}}])",
        R"([{"index": 7, "sink": 11}])", R"([{"index": 12, "source": 3}, {"index": 99, "source": 4}])"
    );
    TEST_CHECK(parsedSnap.available);
    TEST_CHECK(parsedSnap.defaultSinkName == "bsdbluez_headset");
    TEST_CHECK(parsedSnap.modules.size() == 2U);
    TEST_CHECK(parsedSnap.sinks.size() == 2U);
    TEST_CHECK(parsedSnap.sources.size() == 2U);
    TEST_CHECK(!parsedSnap.sources[0].isMonitor);
    TEST_CHECK(parsedSnap.sources[1].isMonitor);
    TEST_CHECK(parsedSnap.sinkInputs.size() == 1U && parsedSnap.sinkInputs[0].targetIndex == 11U);
    TEST_CHECK(parsedSnap.sourceOutputs.size() == 2U);
    TEST_CHECK(freebsd_bt_audio::resolveFallbackSink(parsedSnap, "oss_output.dsp3") == "oss_output.dsp3");
    TEST_CHECK(freebsd_bt_audio::resolveFallbackSource(parsedSnap, "oss_input.dsp3") == "oss_input.dsp3");

    const auto a2dpDev = makeBtDevice("a2dp_sink", "/dev/dsp.bta2dp", 48000U, 2U, "Vasyl's AirPods");
    const auto builtA2dp = freebsd_bt_audio::buildModuleOssLoadArgs(a2dpDev);
    TEST_CHECK(
        (builtA2dp
         == std::vector<std::string>{
             "pactl",
             "load-module",
             "module-oss",
             "device=/dev/dsp.bta2dp",
             "sink_name=bsdbluez_headset",
             "record=0",
             "rate=48000",
             "channels=2",
             "sink_properties='device.description=\"Vasyl s AirPods\"'",
         })
    );

    const auto hfpDev = makeBtDevice("hfp_hf", "/dev/dsp.bthfp", 16000U, 1U, "AirPods Pro 2");
    const auto builtHfp = freebsd_bt_audio::buildModuleOssLoadArgs(hfpDev);
    TEST_CHECK(
        (builtHfp
         == std::vector<std::string>{
             "pactl",
             "load-module",
             "module-oss",
             "device=/dev/dsp.bthfp",
             "sink_name=bsdbluez_headset",
             "source_name=bsdbluez_headset_mic",
             "rate=16000",
             "channels=1",
             "sink_properties='device.description=\"AirPods Pro 2\"'",
             "source_properties='device.description=\"AirPods Pro 2\"'",
         })
    );
  }

  void testStandaloneA2dpAttachAndIdempotency() {
    MockPulseHarness harness;
    FreebsdBluetoothAudioRouter router(harness.ops());

    auto dev = makeBtDevice("a2dp_sink", "/dev/dsp.bta2dp");
    router.syncDevices(std::vector<BluetoothDeviceInfo>{dev});

    TEST_CHECK(harness.timers.empty());
    TEST_CHECK(harness.commands.size() == 3U);
    TEST_CHECK(harness.commands[0][1] == "load-module");
    TEST_CHECK(harness.commands[1] == (std::vector<std::string>{"pactl", "set-default-sink", "bsdbluez_headset"}));
    TEST_CHECK(harness.commands[2] == (std::vector<std::string>{"pactl", "move-sink-input", "7", "bsdbluez_headset"}));
    TEST_CHECK(harness.snap.defaultSinkName == "bsdbluez_headset");
    TEST_CHECK(harness.snap.sinkInputs[0].targetIndex == 11U);
    TEST_CHECK(router.savedDefaultSink() == "oss_output.dsp3");
    TEST_CHECK(harness.topologyNotifications == 1);

    // Unrelated battery/RSSI update must not issue any pactl commands or reload module-oss.
    harness.commands.clear();
    dev.batteryPercent = 80U;
    dev.hasBattery = true;
    router.syncDevices(std::vector<BluetoothDeviceInfo>{dev});
    TEST_CHECK(harness.commands.empty());
  }

  void testCooperationWithBsdbluezApplet() {
    MockPulseHarness harness;
    PulseModuleInfo appletMod;
    appletMod.index = 41U;
    appletMod.name = "module-oss";
    appletMod.argument = "device=/dev/dsp.bta2dp sink_name=bsdbluez_headset record=0 rate=48000 channels=2";
    appletMod.parsedOssArgs = freebsd_bt_audio::parseOssModuleArgs(appletMod.argument);
    harness.snap.modules.push_back(appletMod);
    harness.snap.sinks.push_back({.index = 11U, .name = "bsdbluez_headset"});

    FreebsdBluetoothAudioRouter router(harness.ops());
    const auto dev = makeBtDevice("a2dp_sink", "/dev/dsp.bta2dp");
    router.syncDevices(std::vector<BluetoothDeviceInfo>{dev});

    // Must NOT unload or reload bsdbluez-applet's module; only routes default sink + active stream.
    for (const auto& cmd : harness.commands) {
      TEST_CHECK(cmd[1] != "unload-module");
      TEST_CHECK(cmd[1] != "load-module");
    }
    TEST_CHECK(harness.commands.size() == 2U);
    TEST_CHECK(harness.commands[0] == (std::vector<std::string>{"pactl", "set-default-sink", "bsdbluez_headset"}));
    TEST_CHECK(harness.commands[1] == (std::vector<std::string>{"pactl", "move-sink-input", "7", "bsdbluez_headset"}));

    // If user manually switches default sink back to internal speakers while BT stays connected,
    // subsequent updates do not fight the user's choice.
    harness.commands.clear();
    harness.snap.defaultSinkName = "oss_output.dsp3";
    auto updatedDev = dev;
    updatedDev.batteryPercent = 55U;
    router.syncDevices(std::vector<BluetoothDeviceInfo>{updatedDev});
    TEST_CHECK(harness.commands.empty());
  }

  void testMoveStreamsBeforeUnloadAndProfileSwitchAsyncSettle() {
    MockPulseHarness harness;
    // Also add an active mic stream and a monitor peak-meter stream (which must not be moved).
    harness.snap.sourceOutputs = {
        {.index = 12U, .targetIndex = 3U, .hasTargetIndex = true},
        {.index = 99U, .targetIndex = 4U, .hasTargetIndex = true}, // oss_output.dsp3.monitor
    };

    FreebsdBluetoothAudioRouter router(harness.ops());
    const auto a2dp = makeBtDevice("a2dp_sink", "/dev/dsp.bta2dp", 48000U, 2U);
    router.syncDevices(std::vector<BluetoothDeviceInfo>{a2dp});
    TEST_CHECK(harness.snap.modules.size() == 1U);
    const std::uint32_t oldModIdx = harness.snap.modules[0].index;

    // Switch A2DP -> HFP while /dev/dsp.bthfp takes one poll cycle to spawn.
    harness.commands.clear();
    harness.dspAccessible = false;
    const auto hfp = makeBtDevice("hfp_hf", "/dev/dsp.bthfp", 16000U, 1U);
    router.syncDevices(std::vector<BluetoothDeviceInfo>{hfp});

    // Streams must be moved to fallback BEFORE unloading module-oss, and no load-module yet!
    TEST_CHECK(harness.commands.size() == 3U);
    TEST_CHECK(harness.commands[0] == (std::vector<std::string>{"pactl", "move-sink-input", "7", "oss_output.dsp3"}));
    TEST_CHECK(harness.commands[1] == (std::vector<std::string>{"pactl", "set-default-sink", "oss_output.dsp3"}));
    TEST_CHECK(harness.commands[2] == (std::vector<std::string>{"pactl", "unload-module", std::to_string(oldModIdx)}));
    TEST_CHECK(harness.snap.modules.empty());
    TEST_CHECK(router.hasPendingTransition());
    TEST_CHECK(harness.timers.size() == 1U);
    TEST_CHECK(harness.timers[0].first == freebsd_bt_audio::kProfileSwitchSettleDelay);

    // Fire 350ms settle timer while /dev/dsp.bthfp is still inaccessible -> schedules 100ms DSP poll.
    harness.commands.clear();
    TEST_CHECK(harness.fireLatestTimer());
    TEST_CHECK(harness.commands.empty());
    TEST_CHECK(router.hasPendingTransition());
    TEST_CHECK(harness.timers.size() == 1U);
    TEST_CHECK(harness.timers[0].first == freebsd_bt_audio::kDspPollInterval);

    // /dev/dsp.bthfp becomes accessible -> loads HFP module, sets default sink/source, moves non-monitor streams.
    harness.dspAccessible = true;
    TEST_CHECK(harness.fireLatestTimer());
    TEST_CHECK(!router.hasPendingTransition());
    TEST_CHECK(harness.snap.modules.size() == 1U);
    TEST_CHECK(harness.commands[0][1] == "load-module");
    TEST_CHECK(harness.snap.defaultSinkName == "bsdbluez_headset");
    TEST_CHECK(harness.snap.defaultSourceName == "bsdbluez_headset_mic");
    TEST_CHECK(harness.snap.sinkInputs[0].targetIndex == 12U);
    TEST_CHECK(harness.snap.sourceOutputs[0].targetIndex == 18U);
    TEST_CHECK(harness.snap.sourceOutputs[1].targetIndex == 4U); // monitor untouched

    // Now switch HFP -> A2DP: source-output #12 must move back to oss_input.dsp3 BEFORE unload.
    harness.commands.clear();
    const std::uint32_t hfpModIdx = harness.snap.modules[0].index;
    router.syncDevices(std::vector<BluetoothDeviceInfo>{a2dp});
    TEST_CHECK(harness.commands.size() == 5U);
    TEST_CHECK(harness.commands[0] == (std::vector<std::string>{"pactl", "move-sink-input", "7", "oss_output.dsp3"}));
    TEST_CHECK(
        harness.commands[1] == (std::vector<std::string>{"pactl", "move-source-output", "12", "oss_input.dsp3"})
    );
    TEST_CHECK(harness.commands[2] == (std::vector<std::string>{"pactl", "set-default-sink", "oss_output.dsp3"}));
    TEST_CHECK(harness.commands[3] == (std::vector<std::string>{"pactl", "set-default-source", "oss_input.dsp3"}));
    TEST_CHECK(harness.commands[4] == (std::vector<std::string>{"pactl", "unload-module", std::to_string(hfpModIdx)}));
    TEST_CHECK(harness.timers.size() == 1U);
    TEST_CHECK(harness.timers[0].first == freebsd_bt_audio::kProfileSwitchSettleDelay);
    TEST_CHECK(harness.fireLatestTimer());
    TEST_CHECK(harness.snap.defaultSinkName == "bsdbluez_headset");
    TEST_CHECK(harness.snap.defaultSourceName == "oss_input.dsp3");
  }

  void testSetCodecPreDetachAndReattach() {
    MockPulseHarness harness;
    FreebsdBluetoothAudioRouter router(harness.ops());

    auto dev = makeBtDevice("a2dp_sink", "/dev/dsp.bta2dp", 48000U, 2U);
    router.syncDevices(std::vector<BluetoothDeviceInfo>{dev});
    TEST_CHECK(harness.snap.modules.size() == 1U);
    const std::uint32_t modIdx = harness.snap.modules[0].index;

    // Pre-detach before Audio1.SetCodec(...).
    harness.commands.clear();
    router.prepareForCodecSwitch(dev);
    TEST_CHECK(router.codecSwitchPending());
    TEST_CHECK(harness.snap.modules.empty());
    TEST_CHECK(harness.commands.size() == 3U);
    TEST_CHECK(harness.commands[0] == (std::vector<std::string>{"pactl", "move-sink-input", "7", "oss_output.dsp3"}));
    TEST_CHECK(harness.commands[1] == (std::vector<std::string>{"pactl", "set-default-sink", "oss_output.dsp3"}));
    TEST_CHECK(harness.commands[2] == (std::vector<std::string>{"pactl", "unload-module", std::to_string(modIdx)}));

    // Incidental PropertiesChanged while SetCodec is in flight (even with empty DspDevice) must not re-attach early.
    harness.commands.clear();
    auto midSwitchDev = dev;
    midSwitchDev.audioDspDevice.clear();
    router.syncDevices(std::vector<BluetoothDeviceInfo>{midSwitchDev});
    TEST_CHECK(harness.commands.empty());
    TEST_CHECK(harness.snap.modules.empty());

    // SetCodec reply completes, then PropertiesChanged arrives during the 350ms settle window with 44100 Hz.
    router.onCodecSwitchCompleted(std::vector<BluetoothDeviceInfo>{dev});
    TEST_CHECK(!router.codecSwitchPending());
    TEST_CHECK(router.hasPendingTransition());
    TEST_CHECK(harness.timers.size() == 1U);
    TEST_CHECK(harness.timers[0].first == freebsd_bt_audio::kProfileSwitchSettleDelay);

    dev.activeAudioCodec = "sbc";
    dev.audioSampleRate = 44100U;
    router.syncDevices(std::vector<BluetoothDeviceInfo>{dev});
    // Must keep the active settle timer rather than resetting or bypassing it.
    TEST_CHECK(harness.timers.size() == 1U);

    harness.commands.clear();
    TEST_CHECK(harness.fireLatestTimer());
    TEST_CHECK(harness.snap.modules.size() == 1U);
    TEST_CHECK(harness.snap.modules[0].parsedOssArgs.rate == "44100");
    TEST_CHECK(harness.snap.defaultSinkName == "bsdbluez_headset");
    TEST_CHECK(harness.snap.sinkInputs[0].targetIndex == 12U);
  }

  void testExternalCodecSwitchWithModulePresent() {
    MockPulseHarness harness;
    FreebsdBluetoothAudioRouter router(harness.ops());

    auto dev = makeBtDevice("a2dp_sink", "/dev/dsp.bta2dp", 44100U, 2U);
    dev.activeAudioCodec = "sbc";
    router.syncDevices(std::vector<BluetoothDeviceInfo>{dev});
    TEST_CHECK(harness.snap.modules.size() == 1U);
    TEST_CHECK(harness.snap.modules[0].parsedOssArgs.rate == "44100");
    const std::uint32_t oldModIdx = harness.snap.modules[0].index;

    // External Audio1.SetCodec("aac", "high") while old module-oss is still loaded.
    harness.commands.clear();
    harness.dspAccessible = false;
    dev.activeAudioCodec = "aac";
    dev.audioSampleRate = 48000U;
    router.syncDevices(std::vector<BluetoothDeviceInfo>{dev});

    TEST_CHECK(harness.commands.size() == 3U);
    TEST_CHECK(harness.commands[0] == (std::vector<std::string>{"pactl", "move-sink-input", "7", "oss_output.dsp3"}));
    TEST_CHECK(harness.commands[1] == (std::vector<std::string>{"pactl", "set-default-sink", "oss_output.dsp3"}));
    TEST_CHECK(harness.commands[2] == (std::vector<std::string>{"pactl", "unload-module", std::to_string(oldModIdx)}));
    TEST_CHECK(harness.snap.modules.empty());
    TEST_CHECK(router.hasPendingTransition());
    TEST_CHECK(harness.timers.size() == 1U);
    TEST_CHECK(harness.timers[0].first == freebsd_bt_audio::kProfileSwitchSettleDelay);

    // Settle fires while /dev/dsp.bta2dp is still restarting -> schedules DSP poll.
    harness.commands.clear();
    TEST_CHECK(harness.fireLatestTimer());
    TEST_CHECK(harness.commands.empty());
    TEST_CHECK(harness.timers.size() == 1U);
    TEST_CHECK(harness.timers[0].first == freebsd_bt_audio::kDspPollInterval);

    // /dev/dsp.bta2dp becomes accessible -> reloads module-oss with 48000 Hz and routes stream.
    harness.dspAccessible = true;
    TEST_CHECK(harness.fireLatestTimer());
    TEST_CHECK(!router.hasPendingTransition());
    TEST_CHECK(harness.snap.modules.size() == 1U);
    TEST_CHECK(harness.snap.modules[0].parsedOssArgs.rate == "48000");
    TEST_CHECK(harness.snap.defaultSinkName == "bsdbluez_headset");
    TEST_CHECK(harness.snap.sinkInputs[0].targetIndex == 12U);

    // Transient "aac" -> "" -> "sbc" with old module still loaded preserves codec until "sbc" triggers reload.
    harness.commands.clear();
    dev.activeAudioCodec.clear();
    router.syncDevices(std::vector<BluetoothDeviceInfo>{dev});
    TEST_CHECK(harness.commands.empty());
    TEST_CHECK(!router.hasPendingTransition());
    TEST_CHECK(harness.snap.modules.size() == 1U);

    const std::uint32_t aacModIdx = harness.snap.modules[0].index;
    dev.activeAudioCodec = "sbc";
    dev.audioSampleRate = 44100U;
    router.syncDevices(std::vector<BluetoothDeviceInfo>{dev});
    TEST_CHECK(harness.commands.size() == 3U);
    TEST_CHECK(harness.commands[2] == (std::vector<std::string>{"pactl", "unload-module", std::to_string(aacModIdx)}));
    TEST_CHECK(router.hasPendingTransition());
    TEST_CHECK(harness.timers.size() == 1U);
    TEST_CHECK(harness.timers[0].first == freebsd_bt_audio::kProfileSwitchSettleDelay);

    harness.commands.clear();
    TEST_CHECK(harness.fireLatestTimer());
    TEST_CHECK(!router.hasPendingTransition());
    TEST_CHECK(harness.snap.modules.size() == 1U);
    TEST_CHECK(harness.snap.modules[0].parsedOssArgs.rate == "44100");
    TEST_CHECK(harness.snap.defaultSinkName == "bsdbluez_headset");
  }

  void testExternalCodecSwitchAfterPulseDspShutdown() {
    MockPulseHarness harness;
    FreebsdBluetoothAudioRouter router(harness.ops());

    auto dev = makeBtDevice("a2dp_sink", "/dev/dsp.bta2dp", 44100U, 2U);
    dev.activeAudioCodec = "sbc";
    router.syncDevices(std::vector<BluetoothDeviceInfo>{dev});
    TEST_CHECK(harness.snap.modules.size() == 1U);
    TEST_CHECK(harness.snap.defaultSinkName == "bsdbluez_headset");

    // Simulate PulseAudio DSP shutdown already unloading bsdbluez_headset when bta2dpd restarts.
    harness.commands.clear();
    harness.snap.modules.clear();
    std::erase_if(harness.snap.sinks, [](const PulseNodeInfo& n) { return n.name == "bsdbluez_headset"; });
    harness.snap.defaultSinkName = "oss_output.dsp3";
    harness.snap.sinkInputs[0].targetIndex = 3U;
    harness.dspAccessible = false;

    dev.activeAudioCodec = "aac";
    dev.audioSampleRate = 48000U;
    router.syncDevices(std::vector<BluetoothDeviceInfo>{dev});

    // Must still enforce settle delay + DSP polling and reload module-oss even with no BT module left.
    TEST_CHECK(harness.commands.empty());
    TEST_CHECK(router.hasPendingTransition());
    TEST_CHECK(harness.timers.size() == 1U);
    TEST_CHECK(harness.timers[0].first == freebsd_bt_audio::kProfileSwitchSettleDelay);

    TEST_CHECK(harness.fireLatestTimer());
    TEST_CHECK(harness.commands.empty());
    TEST_CHECK(router.hasPendingTransition());
    TEST_CHECK(harness.timers.size() == 1U);
    TEST_CHECK(harness.timers[0].first == freebsd_bt_audio::kDspPollInterval);

    harness.dspAccessible = true;
    TEST_CHECK(harness.fireLatestTimer());
    TEST_CHECK(!router.hasPendingTransition());
    TEST_CHECK(harness.snap.modules.size() == 1U);
    TEST_CHECK(harness.snap.modules[0].parsedOssArgs.rate == "48000");
    TEST_CHECK(harness.snap.defaultSinkName == "bsdbluez_headset");
    TEST_CHECK(harness.snap.sinkInputs[0].targetIndex == 12U);
    TEST_CHECK(harness.commands.size() == 3U);
    TEST_CHECK(harness.commands[0][1] == "load-module");
    TEST_CHECK(harness.commands[1] == (std::vector<std::string>{"pactl", "set-default-sink", "bsdbluez_headset"}));
    TEST_CHECK(harness.commands[2] == (std::vector<std::string>{"pactl", "move-sink-input", "7", "bsdbluez_headset"}));

    // Steady-state sync afterwards emits no commands.
    harness.commands.clear();
    dev.batteryPercent = 90U;
    dev.hasBattery = true;
    router.syncDevices(std::vector<BluetoothDeviceInfo>{dev});
    TEST_CHECK(harness.commands.empty());
  }

  void testDisconnectAndProfileOffRestore() {
    MockPulseHarness harness;
    harness.snap.sourceOutputs = {{.index = 12U, .targetIndex = 3U, .hasTargetIndex = true}};

    FreebsdBluetoothAudioRouter router(harness.ops());
    const auto hfp = makeBtDevice("hfp_hf", "/dev/dsp.bthfp", 16000U, 1U);
    router.syncDevices(std::vector<BluetoothDeviceInfo>{hfp});
    TEST_CHECK(harness.snap.modules.size() == 1U);
    const std::uint32_t modIdx = harness.snap.modules[0].index;

    // Profile switched to "off" -> moves streams FIRST, restores default sink/source, unloads module.
    harness.commands.clear();
    auto offDev = hfp;
    offDev.activeAudioProfile = "off";
    offDev.audioDspDevice.clear();
    router.syncDevices(std::vector<BluetoothDeviceInfo>{offDev});

    TEST_CHECK(harness.commands.size() == 5U);
    TEST_CHECK(harness.commands[0] == (std::vector<std::string>{"pactl", "move-sink-input", "7", "oss_output.dsp3"}));
    TEST_CHECK(
        harness.commands[1] == (std::vector<std::string>{"pactl", "move-source-output", "12", "oss_input.dsp3"})
    );
    TEST_CHECK(harness.commands[2] == (std::vector<std::string>{"pactl", "set-default-sink", "oss_output.dsp3"}));
    TEST_CHECK(harness.commands[3] == (std::vector<std::string>{"pactl", "set-default-source", "oss_input.dsp3"}));
    TEST_CHECK(harness.commands[4] == (std::vector<std::string>{"pactl", "unload-module", std::to_string(modIdx)}));
    TEST_CHECK(harness.snap.modules.empty());
    TEST_CHECK(router.savedDefaultSink().empty());
    TEST_CHECK(router.savedDefaultSource().empty());

    // Subsequent disconnect emits nothing extra.
    harness.commands.clear();
    router.syncDevices({});
    TEST_CHECK(harness.commands.empty());
  }

  void testStaleTimerCancellationAndDspTimeout() {
    MockPulseHarness harness;
    FreebsdBluetoothAudioRouter router(harness.ops());

    const auto a2dp = makeBtDevice("a2dp_sink", "/dev/dsp.bta2dp");
    router.syncDevices(std::vector<BluetoothDeviceInfo>{a2dp});
    const auto hfp = makeBtDevice("hfp_hf", "/dev/dsp.bthfp", 16000U, 1U);
    router.syncDevices(std::vector<BluetoothDeviceInfo>{hfp});
    TEST_CHECK(router.hasPendingTransition());
    TEST_CHECK(harness.timers.size() == 1U);

    // Disconnect before settle timer fires; stale timer callback must be ignored.
    auto staleCb = std::move(harness.timers.back().second);
    harness.timers.pop_back();
    router.syncDevices({});
    TEST_CHECK(!router.hasPendingTransition());
    harness.commands.clear();
    staleCb();
    TEST_CHECK(harness.commands.empty());

    // DSP access polling stops cleanly after kMaxDspPollAttempts.
    harness.dspAccessible = false;
    router.syncDevices(std::vector<BluetoothDeviceInfo>{a2dp});
    for (int i = 0; i < freebsd_bt_audio::kMaxDspPollAttempts - 1; ++i) {
      TEST_CHECK(router.hasPendingTransition());
      TEST_CHECK(harness.fireLatestTimer());
    }
    TEST_CHECK(!router.hasPendingTransition());
    TEST_CHECK(harness.timers.empty());
  }

} // namespace

int main() {
  testSanitizeAndPathValidation();
  testModuleParsingAndMatching();
  testStandaloneA2dpAttachAndIdempotency();
  testCooperationWithBsdbluezApplet();
  testMoveStreamsBeforeUnloadAndProfileSwitchAsyncSettle();
  testSetCodecPreDetachAndReattach();
  testExternalCodecSwitchWithModulePresent();
  testExternalCodecSwitchAfterPulseDspShutdown();
  testDisconnectAndProfileOffRestore();
  testStaleTimerCancellationAndDspTimeout();
  return 0;
}
