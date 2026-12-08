#include "config/config_service.h"
#include "ipc/ipc_service.h"
#include "platform/freebsd/freebsd_oss_audio_impl.h"
#include "platform/freebsd/freebsd_oss_sound_output.h"
#include "tests/test_check.h"

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <fcntl.h>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {

  using freebsd_oss::OssDeviceSnapshot;
  using freebsd_oss::OssProbeResult;

  OssDeviceSnapshot makeDev(
      int unit, const std::string& name, const std::string& desc, bool canPlay, bool canRec, float playVol,
      bool playMuted, float recVol, bool recMuted
  ) {
    OssDeviceSnapshot dev;
    dev.unit = unit;
    dev.name = name;
    dev.description = desc;
    dev.canPlay = canPlay;
    dev.canRec = canRec;
    dev.playVolume = playVol;
    dev.playMuted = playMuted;
    dev.recVolume = recVol;
    dev.recMuted = recMuted;
    return dev;
  }

  void testBuildAudioState() {
    OssProbeResult probe;
    probe.defaultUnit = 3;
    probe.devices = {
        makeDev(0, "pcm0", "ATI R6xx (HDMI)", true, false, 1.0F, false, 0.0F, false),
        makeDev(1, "pcm1", "ATI R6xx (HDMI)", true, false, 1.0F, false, 0.0F, false),
        makeDev(3, "pcm3", "Realtek ALC294 (Internal Analog)", true, true, 0.75F, false, 0.37F, false),
        makeDev(4, "pcm4", "Realtek ALC294 (Left Analog Headphones)", true, false, 0.85F, true, 0.0F, false),
    };

    const AudioState state = freebsd_oss::buildAudioState(probe, std::nullopt);
    TEST_CHECK(state.sinks.size() == 4U);
    TEST_CHECK(state.sources.size() == 1U);
    TEST_CHECK(state.programOutputs.empty());
    TEST_CHECK(state.defaultSinkId == freebsd_oss::kSinkIdBase + 3U);
    TEST_CHECK(state.defaultSourceId == freebsd_oss::kSourceIdBase + 3U);

    // Duplicate HDMI descriptions are disambiguated with device name.
    TEST_CHECK(state.sinks[0].description == "ATI R6xx (HDMI) (pcm0)");
    TEST_CHECK(state.sinks[1].description == "ATI R6xx (HDMI) (pcm1)");
    // Unique descriptions keep exact hardware name.
    TEST_CHECK(state.sinks[2].description == "Realtek ALC294 (Internal Analog)");
    TEST_CHECK(state.sinks[2].isDefault);
    TEST_CHECK(!state.sinks[2].muted);
    TEST_CHECK(state.sinks[3].description == "Realtek ALC294 (Left Analog Headphones)");
    TEST_CHECK(state.sinks[3].muted);
    TEST_NEAR(state.sinks[2].volume, 0.75F, 0.001F);

    TEST_CHECK(state.sources[0].id == freebsd_oss::kSourceIdBase + 3U);
    TEST_CHECK(state.sources[0].isDefault);
    TEST_NEAR(state.sources[0].volume, 0.37F, 0.001F);
  }

  void testUnitIdHelpers() {
    TEST_CHECK(!freebsd_oss::sinkUnitFromNodeId(99U).has_value());
    TEST_CHECK(freebsd_oss::sinkUnitFromNodeId(100U) == std::optional<int>{0});
    TEST_CHECK(freebsd_oss::sinkUnitFromNodeId(103U) == std::optional<int>{3});
    TEST_CHECK(!freebsd_oss::sinkUnitFromNodeId(200U).has_value());
    TEST_CHECK(!freebsd_oss::sourceUnitFromNodeId(199U).has_value());
    TEST_CHECK(freebsd_oss::sourceUnitFromNodeId(203U) == std::optional<int>{3});
    TEST_CHECK(!freebsd_oss::sourceUnitFromNodeId(300U).has_value());
  }

  void testOssAudioImplLifecycleAndControls() {
    OssProbeResult hw;
    hw.defaultUnit = 3;
    hw.devices = {
        makeDev(3, "pcm3", "Realtek ALC294 (Internal Analog)", true, true, 0.75F, false, 0.40F, false),
        makeDev(4, "pcm4", "Realtek ALC294 (Left Analog Headphones)", true, false, 0.50F, false, 0.0F, false),
    };

    int changeCallbacks = 0;
    bool previewCalled = false;
    bool previewIsInput = false;
    std::uint32_t previewId = 0;
    float previewVol = 0.0F;
    bool previewMuted = false;

    FreebsdOssAudioOps ops{
        .probe = [&hw] { return hw; },
        .setPlayVolume =
            [&hw](int unit, float volume) {
              for (auto& d : hw.devices) {
                if (d.unit == unit) {
                  d.playVolume = volume;
                  return true;
                }
              }
              return false;
            },
        .setPlayMuted =
            [&hw](int unit, bool muted) {
              for (auto& d : hw.devices) {
                if (d.unit == unit) {
                  d.playMuted = muted;
                  return true;
                }
              }
              return false;
            },
        .setRecVolume =
            [&hw](int unit, float volume) {
              for (auto& d : hw.devices) {
                if (d.unit == unit) {
                  d.recVolume = volume;
                  return true;
                }
              }
              return false;
            },
        .setRecMuted =
            [&hw](int unit, bool muted) {
              for (auto& d : hw.devices) {
                if (d.unit == unit) {
                  d.recMuted = muted;
                  return true;
                }
              }
              return false;
            },
        .setDefaultUnit =
            [&hw](int unit) {
              hw.defaultUnit = unit;
              return true;
            },
    };

    FreebsdOssAudioImpl audio(ops);
    TEST_CHECK(audio.hasConnected());
    TEST_CHECK(audio.defaultSink() != nullptr);
    TEST_CHECK(audio.defaultSink()->id == 103U);
    TEST_CHECK(audio.defaultSource() != nullptr);
    TEST_CHECK(audio.defaultSource()->id == 203U);

    audio.setChangeCallback([&] { ++changeCallbacks; });
    audio.setVolumePreviewCallback([&](bool isInput, std::uint32_t id, float volume, bool muted) {
      previewCalled = true;
      previewIsInput = isInput;
      previewId = id;
      previewVol = volume;
      previewMuted = muted;
    });

    // Volume & mute writes update hardware via ops and fire change callback.
    audio.setVolume(0.60F);
    TEST_CHECK(changeCallbacks == 1);
    TEST_NEAR(audio.defaultSink()->volume, 0.60F, 0.001F);

    audio.setMuted(true);
    TEST_CHECK(changeCallbacks == 2);
    TEST_CHECK(audio.defaultSink()->muted);

    audio.setMicVolume(0.85F);
    TEST_CHECK(changeCallbacks == 3);
    TEST_NEAR(audio.defaultSource()->volume, 0.85F, 0.001F);

    audio.setMicMuted(true);
    TEST_CHECK(changeCallbacks == 4);
    TEST_CHECK(audio.defaultSource()->muted);

    // Switch default output unit to pcm4.
    audio.setDefaultSink(104U);
    TEST_CHECK(hw.defaultUnit == 4);
    TEST_CHECK(audio.defaultSink()->id == 104U);

    // Preview callback sees current muted flag of node.
    audio.emitVolumePreview(false, 103U, 0.42F);
    TEST_CHECK(previewCalled);
    TEST_CHECK(!previewIsInput);
    TEST_CHECK(previewId == 103U);
    TEST_NEAR(previewVol, 0.42F, 0.001F);
    TEST_CHECK(previewMuted);
  }

  void testOssSoundOutput() {
    const std::vector<float> samples = {-1.5F, -0.5F, 0.0F, 0.5F, 1.5F};
    const std::vector<std::int16_t> pcm = freebsd_oss::convertFloatToS16Le(samples, 0.5F);
    TEST_CHECK(pcm.size() == 5U);
    TEST_CHECK(pcm[0] == -24575);
    TEST_CHECK(pcm[1] == -8192);
    TEST_CHECK(pcm[2] == 0);
    TEST_CHECK(pcm[3] == 8192);
    TEST_CHECK(pcm[4] == 24575);

    const std::vector<float> nanSamples = {std::numeric_limits<float>::quiet_NaN(), 0.5F};
    const std::vector<std::int16_t> nanPcm = freebsd_oss::convertFloatToS16Le(nanSamples, 1.0F);
    TEST_CHECK(nanPcm.size() == 2U && nanPcm[0] == 0 && nanPcm[1] == 16384);

    std::mutex mutex;
    std::condition_variable cv;
    bool done = false;
    std::vector<std::int16_t> playedPcm;
    std::uint32_t playedRate = 0;
    std::uint32_t playedChannels = 0;

    FreebsdOssDspOps dspOps{
        .playPcm = [&](std::span<const std::int16_t> data, std::uint32_t rate, std::uint32_t ch) {
          std::scoped_lock lock(mutex);
          playedPcm.assign(data.begin(), data.end());
          playedRate = rate;
          playedChannels = ch;
          done = true;
          cv.notify_one();
          return true;
        },
    };

    auto buffer = std::make_shared<SoundBuffer>();
    buffer->sampleRate = 48000;
    buffer->channels = 2;
    buffer->samples = {0.5F, -0.5F, 1.0F, -1.0F};

    {
      FreebsdOssSoundOutputImpl output(dspOps);
      output.play("test-tone", buffer, 1.0F);
      std::unique_lock lock(mutex);
      TEST_CHECK(cv.wait_for(lock, std::chrono::seconds(2), [&] { return done; }));
    }

    TEST_CHECK(playedRate == 48000U);
    TEST_CHECK(playedChannels == 2U);
    TEST_CHECK(playedPcm.size() == 4U);
    TEST_CHECK(playedPcm[2] == 32767);
    TEST_CHECK(playedPcm[3] == -32767);
  }

  void testParsePulseAudioState() {
    TEST_CHECK(!freebsd_oss::parsePulseAudioState("not-json", "[]", "[]", "[]").has_value());
    TEST_CHECK(!freebsd_oss::parsePulseAudioState("{}", "{}", "[]", "[]").has_value());

    constexpr std::string_view kInfoJson = R"JSON({
      "default_sink_name": "bsdbluez_headset",
      "default_source_name": "bsdbluez_headset_mic"
    })JSON";
    constexpr std::string_view kSinksJson = R"JSON([
      {
        "index": 3,
        "name": "oss_output.dsp3",
        "description": "3 - Realtek ALC294 (Internal Analog)",
        "mute": false,
        "channel_map": "front-left,front-right",
        "volume": {
          "front-left": {"value": 32768},
          "front-right": {"value": 32768}
        },
        "properties": {"device.icon_name": "audio-card"}
      },
      {
        "index": 11,
        "name": "bsdbluez_headset",
        "description": "AirPods Pro 2",
        "mute": false,
        "channel_map": "mono",
        "volume": {"mono": {"value": 65536}},
        "properties": {"device.icon_name": "audio-headset"}
      }
    ])JSON";
    constexpr std::string_view kSourcesJson = R"JSON([
      {
        "index": 4,
        "name": "oss_output.dsp3.monitor",
        "description": "Monitor of Internal Analog",
        "mute": false,
        "channel_map": "front-left,front-right",
        "volume": {"front-left": {"value": 65536}, "front-right": {"value": 65536}},
        "properties": {"device.class": "monitor", "device.icon_name": "audio-input-microphone"}
      },
      {
        "index": 3,
        "name": "oss_input.dsp3",
        "description": "3 - Realtek ALC294 (Internal Analog)",
        "mute": false,
        "channel_map": "front-left,front-right",
        "volume": {"front-left": {"value": 49152}, "front-right": {"value": 49152}},
        "properties": {"device.icon_name": "audio-input-microphone"}
      },
      {
        "index": 18,
        "name": "bsdbluez_headset_mic",
        "description": "AirPods Pro 2",
        "mute": true,
        "channel_map": "mono",
        "volume": {"mono": {"value": 65536}},
        "properties": {"device.icon_name": "audio-headset"}
      }
    ])JSON";
    constexpr std::string_view kInputsJson = R"JSON([
      {
        "index": 7,
        "sink": 3,
        "mute": false,
        "channel_map": "front-left,front-right",
        "volume": {"front-left": {"value": 65536}, "front-right": {"value": 65536}},
        "properties": {
          "media.name": "Music Stream",
          "application.name": "Firefox",
          "application.process.binary": "firefox",
          "application.icon_name": "firefox"
        }
      }
    ])JSON";

    const auto parsed = freebsd_oss::parsePulseAudioState(kInfoJson, kSinksJson, kSourcesJson, kInputsJson);
    TEST_CHECK(parsed.has_value());
    TEST_CHECK(parsed->sinks.size() == 2U);
    TEST_CHECK(parsed->sources.size() == 2U); // monitor source excluded
    TEST_CHECK(parsed->programOutputs.size() == 1U);
    TEST_CHECK(parsed->defaultSinkId == freebsd_oss::kPulseSinkIdBase + 11U);
    TEST_CHECK(parsed->defaultSourceId == freebsd_oss::kPulseSourceIdBase + 18U);
    TEST_CHECK(parsed->sinks[1].description == "AirPods Pro 2");
    TEST_CHECK(parsed->sinks[1].iconName == "audio-headset");
    TEST_CHECK(parsed->sinks[1].isDefault);
    TEST_NEAR(parsed->sinks[0].volume, 0.5F, 0.001F);
    TEST_CHECK(parsed->sources[1].description == "AirPods Pro 2");
    TEST_CHECK(parsed->sources[1].muted);
    TEST_CHECK(parsed->sources[1].isDefault);
    TEST_CHECK(parsed->programOutputs[0].id == freebsd_oss::kPulseStreamIdBase + 7U);
    TEST_CHECK(parsed->programOutputs[0].routeSinkId == freebsd_oss::kPulseSinkIdBase + 3U);
    TEST_CHECK(parsed->programOutputs[0].routePinned);
    TEST_CHECK(parsed->programOutputs[0].applicationBinary == "firefox");
  }

  void testPulseAudioHybridRoutingAndFallback() {
    bool pulseAvailable = true;
    std::string defaultSinkName = "oss_output.dsp3";
    std::string defaultSourceName = "oss_input.dsp3";
    float btSinkVol = 1.0F;
    bool btSinkMuted = false;
    float btSourceVol = 1.0F;
    bool btSourceMuted = false;
    float streamVol = 1.0F;
    bool streamMuted = false;
    std::uint32_t streamSinkIdx = 3U;

    OssProbeResult hw;
    hw.defaultUnit = 3;
    hw.devices = {
        makeDev(3, "pcm3", "Realtek ALC294 (Internal Analog)", true, true, 0.80F, false, 0.50F, false),
    };

    FreebsdOssAudioOps ops{
        .probe = [&hw] { return hw; },
        .setPlayVolume = [](int, float) { return true; },
        .setPlayMuted = [](int, bool) { return true; },
        .setRecVolume = [](int, float) { return true; },
        .setRecMuted = [](int, bool) { return true; },
        .setDefaultUnit = [](int) { return true; },
        .probePulse = [&] -> std::optional<AudioState> {
          if (!pulseAvailable) {
            return std::nullopt;
          }
          AudioState st;
          AudioNode spk{
              .id = freebsd_oss::kPulseSinkIdBase + 3U,
              .name = "oss_output.dsp3",
              .description = "Internal Speakers",
              .mediaClass = "Audio/Sink",
              .volume = 0.8F,
              .channelCount = 2U,
              .isDefault = (defaultSinkName == "oss_output.dsp3"),
          };
          AudioNode bt{
              .id = freebsd_oss::kPulseSinkIdBase + 11U,
              .name = "bsdbluez_headset",
              .description = "AirPods Pro 2",
              .iconName = "audio-headset",
              .mediaClass = "Audio/Sink",
              .volume = btSinkVol,
              .muted = btSinkMuted,
              .channelCount = 1U,
              .isDefault = (defaultSinkName == "bsdbluez_headset"),
          };
          st.defaultSinkId = (defaultSinkName == "bsdbluez_headset") ? bt.id : spk.id;
          st.sinks = {spk, bt};

          AudioNode mic{
              .id = freebsd_oss::kPulseSourceIdBase + 3U,
              .name = "oss_input.dsp3",
              .description = "Internal Mic",
              .mediaClass = "Audio/Source",
              .volume = 0.5F,
              .channelCount = 2U,
              .isDefault = (defaultSourceName == "oss_input.dsp3"),
          };
          AudioNode btMic{
              .id = freebsd_oss::kPulseSourceIdBase + 18U,
              .name = "bsdbluez_headset_mic",
              .description = "AirPods Pro 2",
              .iconName = "audio-headset",
              .mediaClass = "Audio/Source",
              .volume = btSourceVol,
              .muted = btSourceMuted,
              .channelCount = 1U,
              .isDefault = (defaultSourceName == "bsdbluez_headset_mic"),
          };
          st.defaultSourceId = (defaultSourceName == "bsdbluez_headset_mic") ? btMic.id : mic.id;
          st.sources = {mic, btMic};

          AudioNode firefox{
              .id = freebsd_oss::kPulseStreamIdBase + 4U,
              .name = "firefox",
              .description = "Video",
              .mediaClass = "Stream/Output/Audio",
              .routePinned = (streamSinkIdx != 3U && defaultSinkName == "oss_output.dsp3")
                  || (streamSinkIdx != 11U && defaultSinkName == "bsdbluez_headset"),
              .routeSinkId = freebsd_oss::kPulseSinkIdBase + streamSinkIdx,
              .volume = streamVol,
              .muted = streamMuted,
              .channelCount = 2U,
          };
          st.programOutputs = {firefox};
          return st;
        },
        .setPulseSinkVolume =
            [&](std::uint32_t idx, std::string_view, float vol) {
              if (idx == 11U) {
                btSinkVol = vol;
              }
              return true;
            },
        .setPulseSinkMuted =
            [&](std::uint32_t idx, std::string_view, bool muted) {
              if (idx == 11U) {
                btSinkMuted = muted;
              }
              return true;
            },
        .setPulseDefaultSink =
            [&](std::uint32_t, std::string_view name) {
              defaultSinkName = std::string(name);
              return true;
            },
        .setPulseSourceVolume =
            [&](std::uint32_t idx, std::string_view, float vol) {
              if (idx == 18U) {
                btSourceVol = vol;
              }
              return true;
            },
        .setPulseSourceMuted =
            [&](std::uint32_t idx, std::string_view, bool muted) {
              if (idx == 18U) {
                btSourceMuted = muted;
              }
              return true;
            },
        .setPulseDefaultSource =
            [&](std::uint32_t, std::string_view name) {
              defaultSourceName = std::string(name);
              return true;
            },
        .setPulseStreamVolume =
            [&](std::uint32_t, float vol) {
              streamVol = vol;
              return true;
            },
        .setPulseStreamMuted =
            [&](std::uint32_t, bool muted) {
              streamMuted = muted;
              return true;
            },
        .movePulseStream =
            [&](std::uint32_t, std::uint32_t sinkIdx, std::string_view) {
              streamSinkIdx = sinkIdx;
              return true;
            },
    };

    FreebsdOssAudioImpl audio(ops);
    TEST_CHECK(audio.defaultSink() != nullptr && audio.defaultSink()->name == "oss_output.dsp3");

    // Switch default sink and source to AirPods Pro 2.
    audio.setDefaultSink(freebsd_oss::kPulseSinkIdBase + 11U);
    audio.setDefaultSource(freebsd_oss::kPulseSourceIdBase + 18U);
    TEST_CHECK(audio.defaultSink()->description == "AirPods Pro 2");
    TEST_CHECK(audio.defaultSource()->description == "AirPods Pro 2");

    // Control volume/mute on AirPods sink/source and Firefox stream, and route stream.
    audio.setVolume(0.65F);
    audio.setMuted(true);
    audio.setMicVolume(0.70F);
    audio.setMicMuted(true);
    TEST_NEAR(btSinkVol, 0.65F, 0.001F);
    TEST_CHECK(btSinkMuted);
    TEST_NEAR(btSourceVol, 0.70F, 0.001F);
    TEST_CHECK(btSourceMuted);

    audio.setProgramOutputVolume(freebsd_oss::kPulseStreamIdBase + 4U, 0.45F);
    audio.setProgramOutputMuted(freebsd_oss::kPulseStreamIdBase + 4U, true);
    audio.moveProgramOutput(freebsd_oss::kPulseStreamIdBase + 4U, 0U);
    TEST_NEAR(streamVol, 0.45F, 0.001F);
    TEST_CHECK(streamMuted);
    TEST_CHECK(streamSinkIdx == 11U);

    // Fallback cleanly to libmixer(3) OSS state when PulseAudio becomes unavailable.
    pulseAvailable = false;
    audio.setSinkMuted(freebsd_oss::kPulseSinkIdBase + 11U, false);
    // Simulate poll interval elapsing by calling setDefaultSource fallback or checking probePulse=false on next
    // connect.
    FreebsdOssAudioImpl fallbackAudio(ops);
    TEST_CHECK(fallbackAudio.defaultSink() != nullptr);
    TEST_CHECK(fallbackAudio.defaultSink()->id == freebsd_oss::kSinkIdBase + 3U);
  }

  void testIsRelevantPulseSubscribeLine() {
    // Audio-relevant PulseAudio subscribe events.
    TEST_CHECK(freebsd_oss::isRelevantPulseSubscribeLine("Event 'change' on sink #10"));
    TEST_CHECK(freebsd_oss::isRelevantPulseSubscribeLine("Event 'new' on sink #0"));
    TEST_CHECK(freebsd_oss::isRelevantPulseSubscribeLine("Event 'remove' on source #3"));
    TEST_CHECK(freebsd_oss::isRelevantPulseSubscribeLine("Event 'change' on source #18\r"));
    TEST_CHECK(freebsd_oss::isRelevantPulseSubscribeLine("Event 'new' on sink-input #7"));
    TEST_CHECK(freebsd_oss::isRelevantPulseSubscribeLine("Event 'change' on source-output #2"));
    TEST_CHECK(freebsd_oss::isRelevantPulseSubscribeLine("Event 'change' on server #4294967295"));
    TEST_CHECK(freebsd_oss::isRelevantPulseSubscribeLine("Event 'change' on server"));
    TEST_CHECK(freebsd_oss::isRelevantPulseSubscribeLine("Event 'change' on card #1"));

    // Non-audio-relevant, empty, partial, or garbage lines.
    TEST_CHECK(!freebsd_oss::isRelevantPulseSubscribeLine("Event 'new' on client #62"));
    TEST_CHECK(!freebsd_oss::isRelevantPulseSubscribeLine("Event 'change' on client #62"));
    TEST_CHECK(!freebsd_oss::isRelevantPulseSubscribeLine("Event 'remove' on client #62"));
    TEST_CHECK(!freebsd_oss::isRelevantPulseSubscribeLine("Event 'new' on module #4"));
    TEST_CHECK(!freebsd_oss::isRelevantPulseSubscribeLine("Event 'remove' on module #4"));
    TEST_CHECK(!freebsd_oss::isRelevantPulseSubscribeLine("Event 'new' on sample-cache #0"));
    TEST_CHECK(!freebsd_oss::isRelevantPulseSubscribeLine(""));
    TEST_CHECK(!freebsd_oss::isRelevantPulseSubscribeLine("   \r"));
    TEST_CHECK(!freebsd_oss::isRelevantPulseSubscribeLine("Event 'change' on "));
    TEST_CHECK(!freebsd_oss::isRelevantPulseSubscribeLine("Event 'change' on sin"));
    TEST_CHECK(!freebsd_oss::isRelevantPulseSubscribeLine("Event 'change' on sink#10"));
    TEST_CHECK(!freebsd_oss::isRelevantPulseSubscribeLine("Event 'change' on sink-output #1"));
    TEST_CHECK(!freebsd_oss::isRelevantPulseSubscribeLine("Got SIGINT, exiting."));
    TEST_CHECK(!freebsd_oss::isRelevantPulseSubscribeLine("garbage on sink #1"));
  }

  void testConsumePulseSubscribeChunk() {
    std::string buf;
    // Client-only events never trigger refresh and leave buffer empty.
    TEST_CHECK(!freebsd_oss::consumePulseSubscribeChunk(
        buf, "Event 'new' on client #73\nEvent 'change' on client #73\nEvent 'remove' on client #73\n"
    ));
    TEST_CHECK(buf.empty());

    // Partial line split across reads triggers only when complete relevant line arrives.
    TEST_CHECK(!freebsd_oss::consumePulseSubscribeChunk(buf, "Event 'change' on si"));
    TEST_CHECK(!buf.empty());
    TEST_CHECK(freebsd_oss::consumePulseSubscribeChunk(buf, "nk #3\nEvent 'new' on client #74\n"));
    TEST_CHECK(buf.empty());

    // Buffer stays bounded at 16 KB on huge lines without newline, and still parses subsequent events.
    const std::string hugeGarbage(17000U, 'x');
    TEST_CHECK(!freebsd_oss::consumePulseSubscribeChunk(buf, hugeGarbage));
    TEST_CHECK(buf.size() <= 16384U);
    TEST_CHECK(freebsd_oss::consumePulseSubscribeChunk(buf, "\nEvent 'change' on source #18\n"));
    TEST_CHECK(buf.empty());

    using freebsd_oss::PulseSubscribeEventKind;
    TEST_CHECK(freebsd_oss::classifyPulseSubscribeLine("Event 'new' on sink #0") == PulseSubscribeEventKind::Topology);
    TEST_CHECK(
        freebsd_oss::classifyPulseSubscribeLine("Event 'remove' on sink #0") == PulseSubscribeEventKind::Topology
    );
    TEST_CHECK(
        freebsd_oss::classifyPulseSubscribeLine("Event 'new' on source #3") == PulseSubscribeEventKind::Topology
    );
    TEST_CHECK(
        freebsd_oss::classifyPulseSubscribeLine("Event 'remove' on source #3") == PulseSubscribeEventKind::Topology
    );
    TEST_CHECK(
        freebsd_oss::classifyPulseSubscribeLine("Event 'new' on sink-input #7") == PulseSubscribeEventKind::Topology
    );
    TEST_CHECK(
        freebsd_oss::classifyPulseSubscribeLine("Event 'remove' on sink-input #7") == PulseSubscribeEventKind::Topology
    );
    TEST_CHECK(freebsd_oss::classifyPulseSubscribeLine("Event 'new' on card #1") == PulseSubscribeEventKind::Topology);
    TEST_CHECK(
        freebsd_oss::classifyPulseSubscribeLine("Event 'remove' on card #1") == PulseSubscribeEventKind::Topology
    );
    TEST_CHECK(
        freebsd_oss::classifyPulseSubscribeLine("Event 'change' on sink #10") == PulseSubscribeEventKind::Change
    );
    TEST_CHECK(
        freebsd_oss::classifyPulseSubscribeLine("Event 'change' on source #18") == PulseSubscribeEventKind::Change
    );
    TEST_CHECK(
        freebsd_oss::classifyPulseSubscribeLine("Event 'change' on sink-input #7") == PulseSubscribeEventKind::Change
    );
    TEST_CHECK(freebsd_oss::classifyPulseSubscribeLine("Event 'change' on card #1") == PulseSubscribeEventKind::Change);
    TEST_CHECK(freebsd_oss::classifyPulseSubscribeLine("Event 'change' on server") == PulseSubscribeEventKind::Change);

    // Mixed chunk preserves Topology priority regardless of line order.
    TEST_CHECK(
        freebsd_oss::consumePulseSubscribeChunkKind(buf, "Event 'change' on sink #1\nEvent 'new' on sink #2\n")
        == PulseSubscribeEventKind::Topology
    );
    TEST_CHECK(
        freebsd_oss::consumePulseSubscribeChunkKind(buf, "Event 'remove' on source #2\nEvent 'change' on sink #1\n")
        == PulseSubscribeEventKind::Topology
    );
    TEST_CHECK(
        freebsd_oss::consumePulseSubscribeChunkKind(buf, "Event 'change' on sink #1\n")
        == PulseSubscribeEventKind::Change
    );
  }

  void testPulseSubscribeCooldownBypassForTopologyEvents() {
    std::array<int, 2> pipeFds{-1, -1};
    TEST_CHECK(::pipe2(pipeFds.data(), O_NONBLOCK | O_CLOEXEC) == 0);

    bool hasHeadsetSink = false;
    float sinkVol = 0.50F;
    bool sinkMuted = false;
    int probeCalls = 0;

    FreebsdOssAudioOps ops{
        .probe = [] { return OssProbeResult{}; },
        .probePulse = [&] -> std::optional<AudioState> {
          ++probeCalls;
          AudioState st;
          AudioNode spk{
              .id = freebsd_oss::kPulseSinkIdBase + 3U,
              .name = "oss_output.dsp3",
              .description = "Internal Speakers",
              .mediaClass = "Audio/Sink",
              .volume = sinkVol,
              .muted = sinkMuted,
              .channelCount = 2U,
              .isDefault = !hasHeadsetSink,
          };
          st.sinks = {spk};
          st.defaultSinkId = spk.id;
          if (hasHeadsetSink) {
            AudioNode bt{
                .id = freebsd_oss::kPulseSinkIdBase + 12U,
                .name = "bsdbluez_headset",
                .description = "AirPods Pro 2",
                .mediaClass = "Audio/Sink",
                .volume = 0.80F,
                .channelCount = 1U,
                .isDefault = true,
            };
            st.sinks.push_back(bt);
            st.defaultSinkId = bt.id;
          }
          return st;
        },
        .setPulseSinkVolume =
            [&](std::uint32_t, std::string_view, float vol) {
              sinkVol = vol;
              return true;
            },
        .setPulseSinkMuted =
            [&](std::uint32_t, std::string_view, bool muted) {
              sinkMuted = muted;
              return true;
            },
        .pulseSubscribeFd = pipeFds[0],
    };

    auto writeEvent = [&](std::string_view line) {
      const ssize_t written = ::write(pipeFds[1], line.data(), line.size());
      TEST_CHECK(written == static_cast<ssize_t>(line.size()));
    };

    FreebsdOssAudioImpl audio(ops);
    int changeCallbacks = 0;
    audio.setChangeCallback([&] { ++changeCallbacks; });
    TEST_CHECK(probeCalls == 1);

    // Local control change starts the 150 ms self-echo cooldown.
    audio.setVolume(0.75F);
    TEST_CHECK(probeCalls == 2);
    TEST_CHECK(changeCallbacks == 1);

    // 'change' echo arriving immediately inside cooldown is debounced.
    writeEvent("Event 'change' on sink #3\n");
    audio.dispatch();
    TEST_CHECK(probeCalls == 2);
    TEST_CHECK(changeCallbacks == 1);

    // 'new' sink event arriving immediately inside cooldown bypasses cooldown for instant hotplug detection.
    hasHeadsetSink = true;
    writeEvent("Event 'new' on sink #12\n");
    audio.dispatch();
    TEST_CHECK(probeCalls == 3);
    TEST_CHECK(changeCallbacks == 2);
    TEST_CHECK(audio.state().sinks.size() == 2U);

    // Subsequent 'remove' source/card/sink-input events also bypass cooldown after a fresh control change.
    audio.setMuted(true);
    TEST_CHECK(probeCalls == 4);
    hasHeadsetSink = false;
    writeEvent("Event 'remove' on sink #12\n");
    audio.dispatch();
    TEST_CHECK(probeCalls == 5);
    TEST_CHECK(audio.state().sinks.size() == 1U);

    // A 'change' event arriving right after is still debounced within the cooldown window.
    writeEvent("Event 'change' on card #1\n");
    audio.dispatch();
    TEST_CHECK(probeCalls == 5);

    (void)::close(pipeFds[0]);
    (void)::close(pipeFds[1]);
  }

  void testVolumePreviewCallbacksMatchPipeWire() {
    OssProbeResult hw;
    hw.defaultUnit = 3;
    hw.devices = {
        makeDev(3, "pcm3", "Internal", true, true, 0.50F, false, 0.40F, false),
        makeDev(4, "pcm4", "Headphones", true, false, 0.80F, false, 0.00F, false),
    };

    FreebsdOssAudioOps ops{
        .probe = [&hw] { return hw; },
        .setPlayVolume =
            [&hw](int unit, float volume) {
              for (auto& d : hw.devices) {
                if (d.unit == unit) {
                  d.playVolume = volume;
                  return true;
                }
              }
              return false;
            },
        .setPlayMuted =
            [&hw](int unit, bool muted) {
              for (auto& d : hw.devices) {
                if (d.unit == unit) {
                  d.playMuted = muted;
                  return true;
                }
              }
              return false;
            },
        .setRecVolume =
            [&hw](int unit, float volume) {
              for (auto& d : hw.devices) {
                if (d.unit == unit) {
                  d.recVolume = volume;
                  return true;
                }
              }
              return false;
            },
        .setRecMuted =
            [&hw](int unit, bool muted) {
              for (auto& d : hw.devices) {
                if (d.unit == unit) {
                  d.recMuted = muted;
                  return true;
                }
              }
              return false;
            },
    };

    FreebsdOssAudioImpl audio(ops);
    struct PreviewEvent {
      bool isInput = false;
      std::uint32_t id = 0;
      float volume = 0.0F;
      bool muted = false;
    };
    std::vector<PreviewEvent> previews;
    audio.setVolumePreviewCallback([&](bool isInput, std::uint32_t id, float volume, bool muted) {
      previews.push_back({isInput, id, volume, muted});
    });

    // setVolume emits preview even when value repeats (matches PipeWireAudioImpl::setVolume).
    audio.setVolume(0.55F);
    audio.setVolume(0.55F);
    TEST_CHECK(previews.size() == 2U);
    TEST_CHECK(!previews[0].isInput && previews[0].id == 103U && !previews[0].muted);
    TEST_NEAR(previews[0].volume, 0.55F, 0.001F);

    // setMuted emits preview with updated mute state and sink volume.
    audio.setMuted(true);
    TEST_CHECK(previews.size() == 3U);
    TEST_CHECK(!previews[2].isInput && previews[2].id == 103U && previews[2].muted);
    TEST_NEAR(previews[2].volume, 0.55F, 0.001F);

    // Non-default sink controls do not emit default OSD previews; default sink controls do.
    audio.setSinkVolume(104U, 0.70F);
    audio.setSinkMuted(104U, true);
    TEST_CHECK(previews.size() == 3U);

    audio.setSinkVolume(103U, 0.65F);
    audio.setSinkMuted(103U, false);
    TEST_CHECK(previews.size() == 5U);
    TEST_CHECK(!previews[4].muted);

    // Mic controls emit input previews.
    audio.setMicVolume(0.60F);
    audio.setMicMuted(true);
    TEST_CHECK(previews.size() == 7U);
    TEST_CHECK(previews[5].isInput && previews[5].id == 203U);
    TEST_CHECK(previews[6].isInput && previews[6].id == 203U && previews[6].muted);
  }

  [[gnu::noinline]] void bindIpcInFreshFrame(FreebsdOssAudioImpl& audio, IpcService& ipc, const ConfigService& config) {
    audio.registerIpc(ipc, config);
  }

  void testRegisterIpcCommands() {
    float sinkVol = 0.65F;
    bool sinkMuted = false;
    float sourceVol = 0.50F;
    bool sourceMuted = false;

    FreebsdOssAudioOps ops{
        .probe = [] { return OssProbeResult{}; },
        .probePulse = [&] -> std::optional<AudioState> {
          AudioState st;
          AudioNode sink{
              .id = freebsd_oss::kPulseSinkIdBase + 10U,
              .name = "bsdbluez_headset",
              .description = "AirPods Pro 2",
              .mediaClass = "Audio/Sink",
              .volume = sinkVol,
              .muted = sinkMuted,
              .channelCount = 1U,
              .isDefault = true,
          };
          AudioNode source{
              .id = freebsd_oss::kPulseSourceIdBase + 18U,
              .name = "bsdbluez_headset_mic",
              .description = "AirPods Pro 2",
              .mediaClass = "Audio/Source",
              .volume = sourceVol,
              .muted = sourceMuted,
              .channelCount = 1U,
              .isDefault = true,
          };
          st.defaultSinkId = sink.id;
          st.defaultSourceId = source.id;
          st.sinks = {sink};
          st.sources = {source};
          return st;
        },
        .setPulseSinkVolume =
            [&](std::uint32_t, std::string_view, float vol) {
              sinkVol = vol;
              return true;
            },
        .setPulseSinkMuted =
            [&](std::uint32_t, std::string_view, bool muted) {
              sinkMuted = muted;
              return true;
            },
        .setPulseSourceVolume =
            [&](std::uint32_t, std::string_view, float vol) {
              sourceVol = vol;
              return true;
            },
        .setPulseSourceMuted =
            [&](std::uint32_t, std::string_view, bool muted) {
              sourceMuted = muted;
              return true;
            },
    };

    FreebsdOssAudioImpl audio(ops);
    IpcService ipc;
    ConfigService config;
    bindIpcInFreshFrame(audio, ipc, config);

    int previews = 0;
    audio.setVolumePreviewCallback([&](bool, std::uint32_t, float, bool) { ++previews; });

    TEST_CHECK(ipc.execute("volume-up") == "ok\n");
    TEST_NEAR(sinkVol, 0.70F, 0.001F);
    TEST_CHECK(ipc.execute("volume-down") == "ok\n");
    TEST_NEAR(sinkVol, 0.65F, 0.001F);
    TEST_CHECK(ipc.execute("volume-mute") == "ok\n");
    TEST_CHECK(sinkMuted);
    TEST_CHECK(ipc.execute("volume-set 65%") == "ok\n");
    TEST_NEAR(sinkVol, 0.65F, 0.001F);
    TEST_CHECK(ipc.execute("mic-volume-up") == "ok\n");
    TEST_NEAR(sourceVol, 0.55F, 0.001F);
    TEST_CHECK(ipc.execute("mic-volume-down") == "ok\n");
    TEST_NEAR(sourceVol, 0.50F, 0.001F);
    TEST_CHECK(ipc.execute("mic-mute") == "ok\n");
    TEST_CHECK(sourceMuted);
    TEST_CHECK(ipc.execute("mic-volume-set 40%") == "ok\n");
    TEST_NEAR(sourceVol, 0.40F, 0.001F);
    TEST_CHECK(previews == 8);
  }

  void testPulseDefaultSwitchDoesNotPinStreams() {
    std::vector<std::vector<std::string>> commands;
    std::vector<int> ossDefaultUnits;
    auto runSpy = [&](const std::vector<std::string>& args) {
      commands.push_back(args);
      return true;
    };
    auto ossSpy = [&](int unit) {
      ossDefaultUnits.push_back(unit);
      return true;
    };

    // Switching to an OSS PulseAudio sink runs set-default-sink and updates hw.snd.default_unit,
    // without enumerating or moving sink-inputs (which would pin streams in module-stream-restore).
    TEST_CHECK(freebsd_oss::applyPulseDefaultSink(3U, "oss_output.dsp3", runSpy, ossSpy));
    TEST_CHECK(commands.size() == 1U);
    TEST_CHECK((commands[0] == std::vector<std::string>{"pactl", "set-default-sink", "oss_output.dsp3"}));
    TEST_CHECK((ossDefaultUnits == std::vector<int>{3}));

    // Switching to a Bluetooth PulseAudio sink runs set-default-sink only (no OSS unit change, no move-sink-input).
    commands.clear();
    ossDefaultUnits.clear();
    TEST_CHECK(freebsd_oss::applyPulseDefaultSink(11U, "bsdbluez_headset", runSpy, ossSpy));
    TEST_CHECK(commands.size() == 1U);
    TEST_CHECK((commands[0] == std::vector<std::string>{"pactl", "set-default-sink", "bsdbluez_headset"}));
    TEST_CHECK(ossDefaultUnits.empty());

    // Failure in set-default-sink skips hw.snd.default_unit update and returns false.
    TEST_CHECK(!freebsd_oss::applyPulseDefaultSink(
        4U, "oss_output.dsp4", [](const std::vector<std::string>&) { return false; }, ossSpy
    ));
    TEST_CHECK(ossDefaultUnits.empty());

    // Switching default source runs set-default-source only, without move-source-output.
    commands.clear();
    TEST_CHECK(freebsd_oss::applyPulseDefaultSource(18U, "bsdbluez_headset_mic", runSpy));
    TEST_CHECK(commands.size() == 1U);
    TEST_CHECK((commands[0] == std::vector<std::string>{"pactl", "set-default-source", "bsdbluez_headset_mic"}));

    // FreebsdOssAudioImpl::setDefaultSink / setDefaultSource never invoke movePulseStream,
    // while explicit moveProgramOutput continues to invoke movePulseStream.
    commands.clear();
    ossDefaultUnits.clear();
    int moveCalls = 0;
    std::string defaultSinkName = "oss_output.dsp3";
    std::string defaultSourceName = "oss_input.dsp3";

    FreebsdOssAudioOps ops{
        .probe = [] { return OssProbeResult{}; },
        .probePulse = [&] -> std::optional<AudioState> {
          AudioState st;
          st.defaultSinkId = freebsd_oss::kPulseSinkIdBase + (defaultSinkName == "bsdbluez_headset" ? 11U : 3U);
          st.defaultSourceId =
              freebsd_oss::kPulseSourceIdBase + (defaultSourceName == "bsdbluez_headset_mic" ? 18U : 3U);
          st.sinks = {
              AudioNode{
                  .id = freebsd_oss::kPulseSinkIdBase + 3U,
                  .name = "oss_output.dsp3",
                  .description = "Internal Analog",
                  .mediaClass = "Audio/Sink",
                  .channelCount = 2U,
                  .isDefault = defaultSinkName == "oss_output.dsp3",
              },
              AudioNode{
                  .id = freebsd_oss::kPulseSinkIdBase + 11U,
                  .name = "bsdbluez_headset",
                  .description = "AirPods Pro 2",
                  .mediaClass = "Audio/Sink",
                  .channelCount = 2U,
                  .isDefault = defaultSinkName == "bsdbluez_headset",
              },
          };
          st.sources = {
              AudioNode{
                  .id = freebsd_oss::kPulseSourceIdBase + 3U,
                  .name = "oss_input.dsp3",
                  .description = "Internal Mic",
                  .mediaClass = "Audio/Source",
                  .channelCount = 2U,
                  .isDefault = defaultSourceName == "oss_input.dsp3",
              },
              AudioNode{
                  .id = freebsd_oss::kPulseSourceIdBase + 18U,
                  .name = "bsdbluez_headset_mic",
                  .description = "AirPods Pro 2 Mic",
                  .mediaClass = "Audio/Source",
                  .channelCount = 1U,
                  .isDefault = defaultSourceName == "bsdbluez_headset_mic",
              },
          };
          st.programOutputs = {
              AudioNode{
                  .id = freebsd_oss::kPulseStreamIdBase + 7U,
                  .name = "firefox",
                  .description = "Video",
                  .mediaClass = "Stream/Output/Audio",
                  .routeSinkId = freebsd_oss::kPulseSinkIdBase + 3U,
                  .channelCount = 2U,
              },
          };
          return st;
        },
        .setPulseDefaultSink =
            [&](std::uint32_t id, std::string_view name) {
              const bool ok = freebsd_oss::applyPulseDefaultSink(id, name, runSpy, ossSpy);
              if (ok) {
                defaultSinkName = std::string(name);
              }
              return ok;
            },
        .setPulseDefaultSource =
            [&](std::uint32_t id, std::string_view name) {
              const bool ok = freebsd_oss::applyPulseDefaultSource(id, name, runSpy);
              if (ok) {
                defaultSourceName = std::string(name);
              }
              return ok;
            },
        .movePulseStream =
            [&](std::uint32_t, std::uint32_t, std::string_view) {
              ++moveCalls;
              return true;
            },
    };

    FreebsdOssAudioImpl audio(ops);
    audio.setDefaultSink(freebsd_oss::kPulseSinkIdBase + 11U);
    audio.setDefaultSource(freebsd_oss::kPulseSourceIdBase + 18U);
    TEST_CHECK(moveCalls == 0);
    TEST_CHECK(commands.size() == 2U);
    TEST_CHECK((commands[0] == std::vector<std::string>{"pactl", "set-default-sink", "bsdbluez_headset"}));
    TEST_CHECK((commands[1] == std::vector<std::string>{"pactl", "set-default-source", "bsdbluez_headset_mic"}));
    TEST_CHECK(ossDefaultUnits.empty());

    audio.setDefaultSink(freebsd_oss::kPulseSinkIdBase + 3U);
    TEST_CHECK(moveCalls == 0);
    TEST_CHECK(commands.size() == 3U);
    TEST_CHECK((commands[2] == std::vector<std::string>{"pactl", "set-default-sink", "oss_output.dsp3"}));
    TEST_CHECK((ossDefaultUnits == std::vector<int>{3}));

    audio.moveProgramOutput(freebsd_oss::kPulseStreamIdBase + 7U, freebsd_oss::kPulseSinkIdBase + 11U);
    TEST_CHECK(moveCalls == 1);
  }

} // namespace

int main() {
  testBuildAudioState();
  testUnitIdHelpers();
  testOssAudioImplLifecycleAndControls();
  testOssSoundOutput();
  testParsePulseAudioState();
  testPulseAudioHybridRoutingAndFallback();
  testIsRelevantPulseSubscribeLine();
  testConsumePulseSubscribeChunk();
  testPulseSubscribeCooldownBypassForTopologyEvents();
  testVolumePreviewCallbacksMatchPipeWire();
  testRegisterIpcCommands();
  testPulseDefaultSwitchDoesNotPinStreams();
  return 0;
}
