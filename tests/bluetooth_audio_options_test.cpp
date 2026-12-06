#include "dbus/bluetooth/bluetooth_audio_options.h"
#include "i18n/i18n_service.h"
#include "tests/test_check.h"

#include <cstdio>
#include <cstdlib>
#include <print>
#include <string>
#include <vector>

int main(int argc, char* argv[]) {
  if (argc != 2) {
    std::println(stderr, "bluetooth_audio_options_test: expected assets directory");
    return 1;
  }
  ::setenv("NOCTALIA_APP_ASSETS_DIR", argv[1], 1);
  i18n::Service::instance().init("en");

  // A2DP headphones/earbuds with AAC & SBC.
  {
    BluetoothDeviceInfo dev;
    dev.path = "/org/bluez/hci0/dev_AA_BB_CC_DD_EE_FF";
    dev.address = "AA:BB:CC:DD:EE:FF";
    dev.alias = "AirPods Pro 2";
    dev.connected = true;
    dev.availableAudioProfiles = {"a2dp_sink", "hfp_hf", "off"};
    dev.activeAudioProfile = "a2dp_sink";
    dev.availableAudioCodecs = {"aac", "sbc"};
    dev.activeAudioCodec = "aac";
    dev.audioQuality = "high";
    dev.audioDspDevice = "/dev/dsp.bta2dp";
    dev.audioSampleRate = 48000;
    dev.audioChannels = 2;

    const auto profiles = bluetoothAudioProfileOptions(dev);
    TEST_CHECK(profiles.size() == 3);
    TEST_CHECK(profiles[0].id == "a2dp_sink");
    TEST_CHECK(profiles[0].label == "Headphones (A2DP)");
    TEST_CHECK(profiles[0].shortLabel == "Headphones");
    TEST_CHECK(profiles[1].id == "hfp_hf");
    TEST_CHECK(profiles[1].label == "Handsfree (HFP)");
    TEST_CHECK(profiles[1].shortLabel == "Handsfree");
    TEST_CHECK(profiles[2].id == "off");
    TEST_CHECK(profiles[2].label == "Off");
    TEST_CHECK(profiles[2].shortLabel == "Off");
    TEST_CHECK(activeAudioProfileIndex(dev, profiles) == std::optional<std::size_t>{0});

    const auto checkAllSixOptions = [](const std::vector<BluetoothAudioCodecOption>& opts) {
      TEST_CHECK(opts.size() == 6);
      TEST_CHECK(opts[0].codec == "aac" && opts[0].quality == "high" && opts[0].label == "AAC (High)");
      TEST_CHECK(opts[1].codec == "aac" && opts[1].quality == "medium" && opts[1].label == "AAC (Balanced)");
      TEST_CHECK(opts[2].codec == "aac" && opts[2].quality == "low" && opts[2].label == "AAC (Low)");
      TEST_CHECK(opts[3].codec == "sbc" && opts[3].quality == "high" && opts[3].label == "SBC (High)");
      TEST_CHECK(opts[4].codec == "sbc" && opts[4].quality == "medium" && opts[4].label == "SBC (Balanced)");
      TEST_CHECK(opts[5].codec == "sbc" && opts[5].quality == "low" && opts[5].label == "SBC (Low)");
    };

    const auto codecs = bluetoothAudioCodecOptions(dev);
    checkAllSixOptions(codecs);
    TEST_CHECK(activeAudioCodecIndex(dev, codecs) == std::optional<std::size_t>{0});

    // Switching across every codec/quality combination keeps all 6 options available (including "low").
    struct CodecQualityExpectation {
      const char* codec;
      const char* quality;
      std::size_t expectedIndex;
    };
    const CodecQualityExpectation combinations[] = {
        {"aac", "high", 0}, {"aac", "medium", 1}, {"aac", "low", 2},
        {"sbc", "high", 3}, {"sbc", "medium", 4}, {"sbc", "low", 5},
    };
    for (const auto& combo : combinations) {
      dev.activeAudioCodec = combo.codec;
      dev.audioQuality = combo.quality;
      const auto currentOptions = bluetoothAudioCodecOptions(dev);
      checkAllSixOptions(currentOptions);
      TEST_CHECK(activeAudioCodecIndex(dev, currentOptions) == std::optional<std::size_t>{combo.expectedIndex});
    }

    // Switching from "low" to "medium" (Balanced) preserves both "low" options.
    dev.activeAudioCodec = "aac";
    dev.audioQuality = "low";
    checkAllSixOptions(bluetoothAudioCodecOptions(dev));
    dev.audioQuality = "medium";
    const auto afterSwitch = bluetoothAudioCodecOptions(dev);
    checkAllSixOptions(afterSwitch);
    TEST_CHECK(activeAudioCodecIndex(dev, afterSwitch) == std::optional<std::size_t>{1});

    dev.activeAudioCodec = "aac";
    dev.audioQuality = "high";
    TEST_CHECK(bluetoothAudioSummaryText(dev) == "Headphones \u00b7 AAC");
    TEST_CHECK(std::string(bluetoothAudioProfileGlyph(dev.activeAudioProfile)) == "headphones");

    dev.connected = false;
    TEST_CHECK(bluetoothAudioSummaryText(dev).empty());
  }

  // HFP handsfree mode with mSBC & CVSD.
  {
    BluetoothDeviceInfo dev;
    dev.connected = true;
    dev.availableAudioProfiles = {"a2dp_sink", "hfp_hf", "off"};
    dev.activeAudioProfile = "hfp_hf";
    dev.availableAudioCodecs = {"msbc", "cvsd"};
    dev.activeAudioCodec = "msbc";
    dev.audioQuality = "high";

    const auto profiles = bluetoothAudioProfileOptions(dev);
    TEST_CHECK(activeAudioProfileIndex(dev, profiles) == std::optional<std::size_t>{1});

    const auto codecs = bluetoothAudioCodecOptions(dev);
    TEST_CHECK(codecs.size() == 2);
    TEST_CHECK(codecs[0].codec == "msbc" && codecs[0].label == "mSBC (16 kHz)");
    TEST_CHECK(codecs[1].codec == "cvsd" && codecs[1].label == "CVSD (8 kHz)");
    TEST_CHECK(activeAudioCodecIndex(dev, codecs) == std::optional<std::size_t>{0});
    TEST_CHECK(bluetoothAudioSummaryText(dev) == "Handsfree \u00b7 mSBC");
    TEST_CHECK(std::string(bluetoothAudioProfileGlyph(dev.activeAudioProfile)) == "headset");
  }

  // Off profile hides codecs.
  {
    BluetoothDeviceInfo dev;
    dev.connected = true;
    dev.availableAudioProfiles = {"a2dp_sink", "hfp_hf", "off"};
    dev.activeAudioProfile = "off";
    dev.availableAudioCodecs = {};
    dev.activeAudioCodec = "";

    TEST_CHECK(bluetoothAudioCodecOptions(dev).empty());
    TEST_CHECK(bluetoothAudioSummaryText(dev) == "Audio Off");
    TEST_CHECK(std::string(bluetoothAudioProfileGlyph(dev.activeAudioProfile)) == "headphones-off");
  }

  // Device matching & active BT device selection for AudioTab.
  {
    BluetoothDeviceInfo disconnected;
    disconnected.path = "/org/bluez/hci0/dev_11_22_33_44_55_66";
    disconnected.address = "11:22:33:44:55:66";
    disconnected.alias = "Old Headphones";
    disconnected.connected = false;
    disconnected.availableAudioProfiles = {"a2dp_sink", "off"};

    BluetoothDeviceInfo airpods;
    airpods.path = "/org/bluez/hci0/dev_AA_BB_CC_DD_EE_FF";
    airpods.address = "AA:BB:CC:DD:EE:FF";
    airpods.alias = "AirPods Pro 2";
    airpods.connected = true;
    airpods.availableAudioProfiles = {"a2dp_sink", "hfp_hf", "off"};
    airpods.activeAudioProfile = "a2dp_sink";
    airpods.audioDspDevice = "/dev/dsp.bta2dp";

    BluetoothDeviceInfo speaker;
    speaker.path = "/org/bluez/hci0/dev_22_33_44_55_66_77";
    speaker.address = "22:33:44:55:66:77";
    speaker.alias = "Desk Speaker";
    speaker.connected = true;
    speaker.availableAudioProfiles = {"a2dp_sink", "off"};
    speaker.activeAudioProfile = "a2dp_sink";

    const std::vector<BluetoothDeviceInfo> devs{disconnected, airpods, speaker};

    AudioNode pipewireSpeakerSink;
    pipewireSpeakerSink.name = "bluez_output.22_33_44_55_66_77.1";
    pipewireSpeakerSink.description = "Desk Speaker";
    TEST_CHECK(audioNodeMatchesBluetoothDevice(pipewireSpeakerSink, speaker));
    TEST_CHECK(!audioNodeMatchesBluetoothDevice(pipewireSpeakerSink, airpods));
    TEST_CHECK(findActiveBluetoothAudioDevice(devs, &pipewireSpeakerSink, nullptr) == &devs[2]);

    AudioNode bsdOssBtSink;
    bsdOssBtSink.name = "oss_output.dsp.bta2dp";
    bsdOssBtSink.description = "Bluetooth Audio (dsp.bta2dp)";
    TEST_CHECK(audioNodeMatchesBluetoothDevice(bsdOssBtSink, airpods));
    TEST_CHECK(findActiveBluetoothAudioDevice(devs, &bsdOssBtSink, nullptr) == &devs[1]);

    AudioNode internalSpeakerSink;
    internalSpeakerSink.name = "oss_output.dsp0";
    internalSpeakerSink.description = "Built-in Audio";
    TEST_CHECK(!audioNodeMatchesBluetoothDevice(internalSpeakerSink, airpods));
    // Falls back to first connected BT audio device so user can still switch from AudioTab.
    TEST_CHECK(findActiveBluetoothAudioDevice(devs, &internalSpeakerSink, nullptr) == &devs[1]);

    const std::vector<BluetoothDeviceInfo> onlyDisconnected{disconnected};
    TEST_CHECK(findActiveBluetoothAudioDevice(onlyDisconnected, &internalSpeakerSink, nullptr) == nullptr);
  }

  // Quote/apostrophe/backslash normalization & bsdbluez_headset active-audio preference.
  {
    BluetoothDeviceInfo offIdle;
    offIdle.path = "/org/bluez/hci0/dev_10_20_30_40_50_60";
    offIdle.address = "10:20:30:40:50:60";
    offIdle.alias = "Vasyl's AirPods";
    offIdle.connected = true;
    offIdle.availableAudioProfiles = {"a2dp_sink", "hfp_hf", "off"};
    offIdle.activeAudioProfile = "off";
    offIdle.audioDspDevice = "";

    BluetoothDeviceInfo activeAirpods;
    activeAirpods.path = "/org/bluez/hci0/dev_AA_BB_CC_DD_EE_FF";
    activeAirpods.address = "AA:BB:CC:DD:EE:FF";
    activeAirpods.alias = "Vasyl's AirPods";
    activeAirpods.connected = true;
    activeAirpods.availableAudioProfiles = {"a2dp_sink", "hfp_hf", "off"};
    activeAirpods.activeAudioProfile = "a2dp_sink";
    activeAirpods.audioDspDevice = "/dev/dsp.bta2dp";

    BluetoothDeviceInfo quotedDevice;
    quotedDevice.path = "/org/bluez/hci0/dev_77_88_99_AA_BB_CC";
    quotedDevice.address = "77:88:99:AA:BB:CC";
    quotedDevice.alias = R"(Studio "Pro"\Headset)";
    quotedDevice.connected = true;
    quotedDevice.availableAudioProfiles = {"a2dp_sink", "off"};
    quotedDevice.activeAudioProfile = "a2dp_sink";

    AudioNode sanitizedSink;
    sanitizedSink.name = "bsdbluez_headset";
    sanitizedSink.description = "Vasyl s AirPods";
    TEST_CHECK(audioNodeMatchesBluetoothDevice(sanitizedSink, activeAirpods));

    AudioNode sanitizedQuotedSink;
    sanitizedQuotedSink.name = "bsdbluez_headset";
    sanitizedQuotedSink.description = "Studio  Pro Headset";
    TEST_CHECK(audioNodeMatchesBluetoothDevice(sanitizedQuotedSink, quotedDevice));

    BluetoothDeviceInfo punctOnly;
    punctOnly.address = "99:99:99:99:99:99";
    punctOnly.alias = "'\"\\ ";
    TEST_CHECK(!audioNodeMatchesBluetoothDevice(sanitizedSink, punctOnly));

    // Even when an idle/off BT device appears first with the same alias (or matching description),
    // bsdbluez_headset selects the device with activeAudioProfile != "off" and non-empty audioDspDevice.
    const std::vector<BluetoothDeviceInfo> sameAliasDevs{offIdle, activeAirpods};
    TEST_CHECK(findActiveBluetoothAudioDevice(sameAliasDevs, &sanitizedSink, nullptr) == &sameAliasDevs[1]);

    BluetoothDeviceInfo offNamedIdle = offIdle;
    offNamedIdle.alias = "Idle Headset";
    BluetoothDeviceInfo activeNamedAirpods = activeAirpods;
    activeNamedAirpods.alias = "Other AirPods";
    AudioNode staleDescVirtualSink;
    staleDescVirtualSink.name = "bsdbluez_headset";
    staleDescVirtualSink.description = "Idle Headset";
    const std::vector<BluetoothDeviceInfo> staleDescDevs{offNamedIdle, activeNamedAirpods};
    TEST_CHECK(findActiveBluetoothAudioDevice(staleDescDevs, &staleDescVirtualSink, nullptr) == &staleDescDevs[1]);

    // Also works when only defaultSource is bsdbluez_headset_mic.
    AudioNode internalSpeaker;
    internalSpeaker.name = "oss_output.dsp0";
    internalSpeaker.description = "Built-in Audio";
    AudioNode virtualMic;
    virtualMic.name = "bsdbluez_headset_mic";
    virtualMic.description = "Vasyl s AirPods";
    TEST_CHECK(findActiveBluetoothAudioDevice(sameAliasDevs, &internalSpeaker, &virtualMic) == &sameAliasDevs[1]);

    // When multiple active devices exist, prefer the one with a populated audioDspDevice.
    BluetoothDeviceInfo activeNoDsp = activeAirpods;
    activeNoDsp.path = "/org/bluez/hci0/dev_01_02_03_04_05_06";
    activeNoDsp.address = "01:02:03:04:05:06";
    activeNoDsp.audioDspDevice = "";
    const std::vector<BluetoothDeviceInfo> activeNoDspFirst{activeNoDsp, activeAirpods};
    TEST_CHECK(findActiveBluetoothAudioDevice(activeNoDspFirst, &sanitizedSink, nullptr) == &activeNoDspFirst[1]);
  }

  return 0;
}
