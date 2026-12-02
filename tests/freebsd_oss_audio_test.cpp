#include "platform/freebsd/freebsd_oss_audio_impl.h"
#include "platform/freebsd/freebsd_oss_sound_output.h"
#include "tests/test_check.h"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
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

} // namespace

int main() {
  testBuildAudioState();
  testUnitIdHelpers();
  testOssAudioImplLifecycleAndControls();
  testOssSoundOutput();
  return 0;
}
