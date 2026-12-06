#include "platform/freebsd/freebsd_oss_audio_impl.h"

#include "config/config_service.h"
#include "core/log.h"
#include "ipc/ipc_arg_parse.h"
#include "ipc/ipc_service.h"
#include "system/process.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <format>
#include <memory>
#include <nlohmann/json.hpp>
#include <span>
#include <string>
#include <string_view>
#include <unistd.h>
#include <unordered_map>
#include <utility>

#ifdef __FreeBSD__
#include <csignal>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
extern "C" {
#include <mixer.h>
}
#endif

namespace {

  constexpr Logger kLog("audio.oss");
  constexpr float kVolumeStepDefault = 0.05F;
  constexpr auto kOssPollInterval = std::chrono::milliseconds(1000);
  constexpr auto kPulseFallbackPollInterval = std::chrono::milliseconds(5000);
  constexpr auto kSelfSubscribeCooldown = std::chrono::milliseconds(150);
  constexpr std::size_t kMaxPulseSubscribeBufBytes = 16384;
  constexpr auto kVolumeHoldWindow = std::chrono::milliseconds(800);
  constexpr auto kVolumeHoldMinIpcInterval = std::chrono::milliseconds(50);

#ifdef __FreeBSD__
  [[nodiscard]] std::string trimCString(const char* raw, std::size_t maxLen) {
    if (raw == nullptr) {
      return {};
    }
    const std::size_t len = ::strnlen(raw, maxLen);
    std::string_view sv(raw, len);
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t')) {
      sv.remove_prefix(1);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t')) {
      sv.remove_suffix(1);
    }
    return std::string(sv);
  }

  [[nodiscard]] struct mix_dev*
  findPreferredMixerDev(struct mixer* mix, std::initializer_list<const char*> candidates) {
    if (mix == nullptr) {
      return nullptr;
    }
    for (const char* name : candidates) {
      if (struct mix_dev* dev = ::mixer_get_dev_byname(mix, name); dev != nullptr) {
        return dev;
      }
    }
    return nullptr;
  }

  [[nodiscard]] struct mix_dev* findPlayDev(struct mixer* mix) {
    return findPreferredMixerDev(mix, {"vol", "pcm", "ogain", "speaker"});
  }

  [[nodiscard]] struct mix_dev* findRecDev(struct mixer* mix) {
    return findPreferredMixerDev(mix, {"rec", "mic", "igain", "line"});
  }

  using MixerPtr = std::unique_ptr<struct mixer, decltype(&::mixer_close)>;

  [[nodiscard]] float averageVolume(const struct mix_dev* dev) noexcept {
    if (dev == nullptr) {
      return 0.0F;
    }
    return std::clamp(0.5F * (dev->vol.left + dev->vol.right), 0.0F, 1.0F);
  }

  [[nodiscard]] std::string openPathForUnit(int unit) {
    std::array<char, 64> pathBuf{};
    if (::mixer_get_path(pathBuf.data(), pathBuf.size(), unit) == 0 && pathBuf[0] != '\0') {
      return std::string(pathBuf.data());
    }
    return std::format("/dev/mixer{}", unit);
  }

  freebsd_oss::OssProbeResult freebsdProbeMixers() {
    freebsd_oss::OssProbeResult result;
    const int nMixers = ::mixer_get_nmixers();
    if (nMixers <= 0) {
      return result;
    }

    result.defaultUnit = ::mixer_get_dunit();

    for (int i = 0; i < nMixers; ++i) {
      const std::string path = openPathForUnit(i);
      const MixerPtr mix(::mixer_open(path.c_str()), &::mixer_close);
      if (mix == nullptr) {
        continue;
      }

      const int unit = mix->unit >= 0 ? mix->unit : i;
      const int mode = ::mixer_get_mode(unit);

      freebsd_oss::OssDeviceSnapshot snap;
      snap.unit = unit;
      snap.name = std::format("pcm{}", unit);

      std::string desc = trimCString(mix->ci.longname, sizeof(mix->ci.longname));
      if (desc.empty()) {
        desc = trimCString(mix->mi.name, sizeof(mix->mi.name));
      }
      snap.description = !desc.empty() ? std::move(desc) : snap.name;

      struct mix_dev* playDev = findPlayDev(mix.get());
      if ((mode < 0 || (mode & MIX_MODE_PLAY) != 0) && playDev != nullptr) {
        snap.canPlay = true;
        snap.playVolume = averageVolume(playDev);
        snap.playMuted = MIX_ISMUTE(mix.get(), playDev->devno) != 0;
      }

      struct mix_dev* recDev = findRecDev(mix.get());
      const bool hasRecMask = mix->recmask != 0;
      if (((mode >= 0 && (mode & MIX_MODE_REC) != 0) || hasRecMask) && recDev != nullptr) {
        snap.canRec = true;
        snap.recVolume = averageVolume(recDev);
        snap.recMuted = MIX_ISMUTE(mix.get(), recDev->devno) != 0;
      }

      if (snap.canPlay || snap.canRec) {
        result.devices.push_back(std::move(snap));
      }
    }

    return result;
  }

  bool freebsdSetDevVolume(int unit, bool isInput, float volume) {
    if (!std::isfinite(volume)) {
      return false;
    }
    const std::string path = openPathForUnit(unit);
    const MixerPtr mix(::mixer_open(path.c_str()), &::mixer_close);
    if (mix == nullptr) {
      return false;
    }

    struct mix_dev* dev = isInput ? findRecDev(mix.get()) : findPlayDev(mix.get());
    if (dev == nullptr) {
      return false;
    }

    // libmixer's mix_volume_t is nested inside struct mix_dev (incomplete in C++),
    // so write the 0..100 stereo volume ioctl directly via MIXER_WRITE(dev->devno).
    const float clamped = std::clamp(volume, 0.0F, 1.0F);
    const int pct = static_cast<int>(std::lround(clamped * 100.0F));
    int packed = (pct & 0x7F) | ((pct & 0x7F) << 8);
    return ::ioctl(mix->fd, MIXER_WRITE(dev->devno), &packed) == 0;
  }

  bool freebsdSetDevMuted(int unit, bool isInput, bool muted) {
    const std::string path = openPathForUnit(unit);
    const MixerPtr mix(::mixer_open(path.c_str()), &::mixer_close);
    if (mix == nullptr) {
      return false;
    }

    struct mix_dev* dev = isInput ? findRecDev(mix.get()) : findPlayDev(mix.get());
    if (dev == nullptr) {
      return false;
    }

    mix->dev = dev;
    return ::mixer_set_mute(mix.get(), muted ? MIX_MUTE : MIX_UNMUTE) == 0;
  }

  bool freebsdSetDefaultUnit(int unit) {
    if (unit < 0) {
      return false;
    }
    const std::string path = openPathForUnit(unit);
    const MixerPtr mix(::mixer_open(path.c_str()), &::mixer_close);
    if (mix == nullptr) {
      return false;
    }
    return ::mixer_set_dunit(mix.get(), unit) == 0;
  }

  constexpr auto kPactlTimeout = std::chrono::milliseconds(1500);

  [[nodiscard]] std::string formatPulseTarget(std::uint32_t rawId, std::string_view name) {
    return !name.empty() ? std::string(name) : std::to_string(rawId);
  }

  [[nodiscard]] std::string formatVolumePercent(float volume) {
    const float clamped = std::clamp(volume, 0.0F, 1.5F);
    const int pct = static_cast<int>(std::lround(clamped * 100.0F));
    return std::format("{}%", pct);
  }

  [[nodiscard]] bool runPactlCmd(const std::vector<std::string>& args) {
    const auto res = process::runSyncWithTimeout(args, kPactlTimeout);
    return static_cast<bool>(res);
  }

  void moveAllPulseStreams(std::string_view listKind, std::string_view moveSubcmd, std::string_view targetName) {
    if (targetName.empty()) {
      return;
    }
    const auto listRes =
        process::runSyncWithTimeout({"pactl", "--format=json", "list", std::string(listKind)}, kPactlTimeout);
    if (!listRes) {
      return;
    }
    const auto arr = nlohmann::json::parse(listRes.out, nullptr, false);
    if (!arr.is_array()) {
      return;
    }
    for (const auto& item : arr) {
      if (item.is_object() && item.contains("index") && item["index"].is_number_integer()) {
        const auto idx = item["index"].get<std::uint32_t>();
        (void)runPactlCmd({"pactl", std::string(moveSubcmd), std::to_string(idx), std::string(targetName)});
      }
    }
  }

  [[nodiscard]] std::optional<int> parseOssOutputUnitFromName(std::string_view name) noexcept {
    static constexpr std::string_view kPrefix = "oss_output.dsp";
    if (!name.starts_with(kPrefix)) {
      return std::nullopt;
    }
    const std::string_view suffix = name.substr(kPrefix.size());
    if (suffix.empty()) {
      return std::nullopt;
    }
    int unit = 0;
    for (const char ch : suffix) {
      if (ch < '0' || ch > '9') {
        return std::nullopt;
      }
      unit = (unit * 10) + (ch - '0');
    }
    return unit;
  }

  [[nodiscard]] std::optional<AudioState> defaultProbePulse() {
    const auto infoRes = process::runSyncWithTimeout({"pactl", "--format=json", "info"}, kPactlTimeout);
    if (!infoRes) {
      return std::nullopt;
    }
    const auto sinksRes = process::runSyncWithTimeout({"pactl", "--format=json", "list", "sinks"}, kPactlTimeout);
    if (!sinksRes) {
      return std::nullopt;
    }
    const auto sourcesRes = process::runSyncWithTimeout({"pactl", "--format=json", "list", "sources"}, kPactlTimeout);
    if (!sourcesRes) {
      return std::nullopt;
    }
    const auto inputsRes =
        process::runSyncWithTimeout({"pactl", "--format=json", "list", "sink-inputs"}, kPactlTimeout);
    const std::string_view inputsJson = inputsRes ? std::string_view(inputsRes.out) : std::string_view("[]");
    return freebsd_oss::parsePulseAudioState(infoRes.out, sinksRes.out, sourcesRes.out, inputsJson);
  }
#endif

  [[nodiscard]] std::string jsonPropString(const nlohmann::json& props, std::string_view key) {
    if (!props.is_object()) {
      return {};
    }
    const auto it = props.find(std::string(key));
    if (it == props.end() || !it->is_string()) {
      return {};
    }
    return it->get<std::string>();
  }

  [[nodiscard]] std::uint32_t countChannelMap(const nlohmann::json& obj, float& volumeOut) {
    volumeOut = 1.0F;
    if (obj.contains("volume") && obj["volume"].is_object() && !obj["volume"].empty()) {
      double sum = 0.0;
      std::uint32_t count = 0U;
      for (const auto& [chName, chObj] : obj["volume"].items()) {
        (void)chName;
        if (chObj.is_object() && chObj.contains("value") && chObj["value"].is_number()) {
          sum += chObj["value"].get<double>() / 65536.0;
          ++count;
        }
      }
      if (count > 0U) {
        volumeOut = std::clamp(static_cast<float>(sum / static_cast<double>(count)), 0.0F, 1.5F);
        return count;
      }
    }
    if (obj.contains("channel_map") && obj["channel_map"].is_string()) {
      const auto& mapStr = obj["channel_map"].get_ref<const std::string&>();
      if (!mapStr.empty()) {
        return static_cast<std::uint32_t>(std::count(mapStr.begin(), mapStr.end(), ',') + 1);
      }
    }
    return 2U;
  }

} // namespace

namespace freebsd_oss {

  std::optional<int> sinkUnitFromNodeId(std::uint32_t id) noexcept {
    if (id < kSinkIdBase || id >= kSourceIdBase) {
      return std::nullopt;
    }
    return static_cast<int>(id - kSinkIdBase);
  }

  std::optional<int> sourceUnitFromNodeId(std::uint32_t id) noexcept {
    if (id < kSourceIdBase || (id - kSourceIdBase) >= (kSourceIdBase - kSinkIdBase)) {
      return std::nullopt;
    }
    return static_cast<int>(id - kSourceIdBase);
  }

  PulseSubscribeEventKind classifyPulseSubscribeLine(std::string_view line) noexcept {
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ' || line.back() == '\t')) {
      line.remove_suffix(1);
    }
    constexpr std::string_view kPrefix = "Event ";
    if (!line.starts_with(kPrefix)) {
      return PulseSubscribeEventKind::None;
    }
    const std::size_t onPos = line.find(" on ", kPrefix.size());
    if (onPos == std::string_view::npos) {
      return PulseSubscribeEventKind::None;
    }
    const std::string_view eventKind = line.substr(kPrefix.size(), onPos - kPrefix.size());
    const std::string_view rest = line.substr(onPos + 4);

    auto matchesAnyType = [rest](std::span<const std::string_view> types) noexcept {
      return std::ranges::any_of(types, [rest](std::string_view type) {
        return rest == type || (rest.starts_with(type) && rest[type.size()] == ' ');
      });
    };

    static constexpr std::array<std::string_view, 4> kTopologyTypes = {
        "sink",
        "source",
        "sink-input",
        "card",
    };
    static constexpr std::array<std::string_view, 6> kRelevantTypes = {
        "sink", "source", "sink-input", "source-output", "server", "card",
    };

    if ((eventKind == "'new'" || eventKind == "'remove'") && matchesAnyType(kTopologyTypes)) {
      return PulseSubscribeEventKind::Topology;
    }
    if (matchesAnyType(kRelevantTypes)) {
      return PulseSubscribeEventKind::Change;
    }
    return PulseSubscribeEventKind::None;
  }

  PulseSubscribeEventKind consumePulseSubscribeChunkKind(std::string& buffer, std::string_view chunk) {
    if (buffer.size() + chunk.size() > kMaxPulseSubscribeBufBytes) {
      buffer.clear();
    }
    if (chunk.size() > kMaxPulseSubscribeBufBytes) {
      chunk.remove_prefix(chunk.size() - kMaxPulseSubscribeBufBytes);
    }
    buffer.append(chunk);

    auto result = PulseSubscribeEventKind::None;
    std::size_t pos = 0;
    while (true) {
      const std::size_t nl = buffer.find('\n', pos);
      if (nl == std::string::npos) {
        break;
      }
      const std::string_view line(buffer.data() + pos, nl - pos);
      result = mergePulseSubscribeEvent(result, classifyPulseSubscribeLine(line));
      pos = nl + 1;
    }
    if (pos > 0) {
      buffer.erase(0, pos);
    }
    return result;
  }

  bool isRelevantPulseSubscribeLine(std::string_view line) noexcept {
    return classifyPulseSubscribeLine(line) != PulseSubscribeEventKind::None;
  }

  bool consumePulseSubscribeChunk(std::string& buffer, std::string_view chunk) {
    return consumePulseSubscribeChunkKind(buffer, chunk) != PulseSubscribeEventKind::None;
  }

  AudioState buildAudioState(const OssProbeResult& probe, std::optional<int> selectedSourceUnit) {
    AudioState state;

    auto unitInRange = [](int unit) noexcept { return unit >= 0 && unit < 100; };

    std::unordered_map<std::string, int> playDescCounts;
    std::unordered_map<std::string, int> recDescCounts;
    for (const auto& dev : probe.devices) {
      if (!unitInRange(dev.unit)) {
        continue;
      }
      if (dev.canPlay) {
        ++playDescCounts[dev.description];
      }
      if (dev.canRec) {
        ++recDescCounts[dev.description];
      }
    }

    int chosenSinkUnit = -1;
    for (const auto& dev : probe.devices) {
      if (unitInRange(dev.unit) && dev.canPlay && dev.unit == probe.defaultUnit) {
        chosenSinkUnit = dev.unit;
        break;
      }
    }
    if (chosenSinkUnit < 0) {
      for (const auto& dev : probe.devices) {
        if (unitInRange(dev.unit) && dev.canPlay) {
          chosenSinkUnit = dev.unit;
          break;
        }
      }
    }

    int chosenSourceUnit = -1;
    if (selectedSourceUnit.has_value()) {
      for (const auto& dev : probe.devices) {
        if (unitInRange(dev.unit) && dev.canRec && dev.unit == *selectedSourceUnit) {
          chosenSourceUnit = dev.unit;
          break;
        }
      }
    }
    if (chosenSourceUnit < 0) {
      for (const auto& dev : probe.devices) {
        if (unitInRange(dev.unit) && dev.canRec && dev.unit == probe.defaultUnit) {
          chosenSourceUnit = dev.unit;
          break;
        }
      }
    }
    if (chosenSourceUnit < 0) {
      for (const auto& dev : probe.devices) {
        if (unitInRange(dev.unit) && dev.canRec) {
          chosenSourceUnit = dev.unit;
          break;
        }
      }
    }

    for (const auto& dev : probe.devices) {
      if (!unitInRange(dev.unit)) {
        continue;
      }
      if (dev.canPlay) {
        AudioNode node;
        node.id = kSinkIdBase + static_cast<std::uint32_t>(dev.unit);
        node.name = dev.name;
        node.description =
            playDescCounts[dev.description] > 1 ? std::format("{} ({})", dev.description, dev.name) : dev.description;
        node.mediaClass = "Audio/Sink";
        node.volume = std::clamp(dev.playVolume, 0.0F, 1.0F);
        node.muted = dev.playMuted;
        node.channelCount = 2;
        node.isDefault = dev.unit == chosenSinkUnit;
        node.available = true;
        if (node.isDefault) {
          state.defaultSinkId = node.id;
        }
        state.sinks.push_back(std::move(node));
      }

      if (dev.canRec) {
        AudioNode node;
        node.id = kSourceIdBase + static_cast<std::uint32_t>(dev.unit);
        node.name = dev.name;
        node.description =
            recDescCounts[dev.description] > 1 ? std::format("{} ({})", dev.description, dev.name) : dev.description;
        node.mediaClass = "Audio/Source";
        node.volume = std::clamp(dev.recVolume, 0.0F, 1.0F);
        node.muted = dev.recMuted;
        node.channelCount = 2;
        node.isDefault = dev.unit == chosenSourceUnit;
        node.available = true;
        if (node.isDefault) {
          state.defaultSourceId = node.id;
        }
        state.sources.push_back(std::move(node));
      }
    }

    return state;
  }

  std::optional<AudioState> parsePulseAudioState(
      std::string_view infoJson, std::string_view sinksJson, std::string_view sourcesJson,
      std::string_view sinkInputsJson
  ) {
    const auto infoObj = nlohmann::json::parse(infoJson, nullptr, false);
    const auto sinksArr = nlohmann::json::parse(sinksJson, nullptr, false);
    const auto sourcesArr = nlohmann::json::parse(sourcesJson, nullptr, false);
    const auto inputsArr = nlohmann::json::parse(sinkInputsJson.empty() ? "[]" : sinkInputsJson, nullptr, false);

    if (!infoObj.is_object() || !sinksArr.is_array() || !sourcesArr.is_array()) {
      return std::nullopt;
    }

    const std::string defaultSinkName =
        (infoObj.contains("default_sink_name") && infoObj["default_sink_name"].is_string())
        ? infoObj["default_sink_name"].get<std::string>()
        : std::string{};
    const std::string defaultSourceName =
        (infoObj.contains("default_source_name") && infoObj["default_source_name"].is_string())
        ? infoObj["default_source_name"].get<std::string>()
        : std::string{};

    AudioState state;
    std::unordered_map<std::uint32_t, std::uint32_t> pulseIdxToNodeId;

    for (const auto& item : sinksArr) {
      if (!item.is_object() || !item.contains("index") || !item["index"].is_number_integer()) {
        continue;
      }
      const auto rawIdx = item["index"].get<std::int64_t>();
      if (rawIdx < 0 || rawIdx >= 10000) {
        continue;
      }
      const auto idx = static_cast<std::uint32_t>(rawIdx);
      const nlohmann::json& props = item.contains("properties") ? item["properties"] : nlohmann::json{};

      AudioNode node;
      node.id = kPulseSinkIdBase + idx;
      node.name = (item.contains("name") && item["name"].is_string()) ? item["name"].get<std::string>() : "";
      std::string desc = (item.contains("description") && item["description"].is_string())
          ? item["description"].get<std::string>()
          : std::string{};
      if (desc.empty()) {
        desc = jsonPropString(props, "device.description");
      }
      if (desc.empty()) {
        desc = node.name;
      }
      node.description = std::move(desc);
      node.iconName = jsonPropString(props, "device.icon_name");
      node.mediaClass = "Audio/Sink";
      node.muted = item.contains("mute") && item["mute"].is_boolean() && item["mute"].get<bool>();
      node.channelCount = countChannelMap(item, node.volume);
      node.isDefault = !defaultSinkName.empty() && node.name == defaultSinkName;
      node.available = true;
      if (node.isDefault) {
        state.defaultSinkId = node.id;
      }
      pulseIdxToNodeId[idx] = node.id;
      state.sinks.push_back(std::move(node));
    }

    if (state.defaultSinkId == 0U && !state.sinks.empty()) {
      state.sinks.front().isDefault = true;
      state.defaultSinkId = state.sinks.front().id;
    }

    for (const auto& item : sourcesArr) {
      if (!item.is_object() || !item.contains("index") || !item["index"].is_number_integer()) {
        continue;
      }
      const auto rawIdx = item["index"].get<std::int64_t>();
      if (rawIdx < 0 || rawIdx >= 10000) {
        continue;
      }
      const std::string name =
          (item.contains("name") && item["name"].is_string()) ? item["name"].get<std::string>() : "";
      const nlohmann::json& props = item.contains("properties") ? item["properties"] : nlohmann::json{};
      const std::string devClass = jsonPropString(props, "device.class");
      if (devClass == "monitor" || name.ends_with(".monitor")) {
        continue;
      }

      const auto idx = static_cast<std::uint32_t>(rawIdx);
      AudioNode node;
      node.id = kPulseSourceIdBase + idx;
      node.name = name;
      std::string desc = (item.contains("description") && item["description"].is_string())
          ? item["description"].get<std::string>()
          : std::string{};
      if (desc.empty()) {
        desc = jsonPropString(props, "device.description");
      }
      if (desc.empty()) {
        desc = node.name;
      }
      node.description = std::move(desc);
      node.iconName = jsonPropString(props, "device.icon_name");
      node.mediaClass = "Audio/Source";
      node.muted = item.contains("mute") && item["mute"].is_boolean() && item["mute"].get<bool>();
      node.channelCount = countChannelMap(item, node.volume);
      node.isDefault = !defaultSourceName.empty() && node.name == defaultSourceName;
      node.available = true;
      if (node.isDefault) {
        state.defaultSourceId = node.id;
      }
      state.sources.push_back(std::move(node));
    }

    if (state.defaultSourceId == 0U && !state.sources.empty()) {
      state.sources.front().isDefault = true;
      state.defaultSourceId = state.sources.front().id;
    }

    if (inputsArr.is_array()) {
      for (const auto& item : inputsArr) {
        if (!item.is_object() || !item.contains("index") || !item["index"].is_number_integer()) {
          continue;
        }
        const auto rawIdx = item["index"].get<std::int64_t>();
        if (rawIdx < 0 || rawIdx >= 10000) {
          continue;
        }
        const auto idx = static_cast<std::uint32_t>(rawIdx);
        const nlohmann::json& props = item.contains("properties") ? item["properties"] : nlohmann::json{};

        AudioNode node;
        node.id = kPulseStreamIdBase + idx;
        node.mediaClass = "Stream/Output/Audio";
        node.applicationName = jsonPropString(props, "application.name");
        node.applicationId = jsonPropString(props, "application.id");
        node.applicationBinary = jsonPropString(props, "application.process.binary");
        node.streamTitle = jsonPropString(props, "media.name");
        node.iconName = jsonPropString(props, "application.icon_name");
        node.name = !node.applicationBinary.empty()
            ? node.applicationBinary
            : (!node.applicationName.empty() ? node.applicationName : std::format("stream-{}", idx));
        node.description = !node.streamTitle.empty()
            ? node.streamTitle
            : (!node.applicationName.empty() ? node.applicationName : node.name);
        node.muted = item.contains("mute") && item["mute"].is_boolean() && item["mute"].get<bool>();
        node.channelCount = countChannelMap(item, node.volume);
        node.available = true;

        if (item.contains("sink") && item["sink"].is_number_integer()) {
          const auto sinkRaw = item["sink"].get<std::int64_t>();
          if (sinkRaw >= 0 && sinkRaw < 10000) {
            const auto sinkIdx = static_cast<std::uint32_t>(sinkRaw);
            if (const auto sit = pulseIdxToNodeId.find(sinkIdx); sit != pulseIdxToNodeId.end()) {
              node.routeSinkId = sit->second;
              node.routePinned = (state.defaultSinkId != 0U && sit->second != state.defaultSinkId);
            }
          }
        }
        state.programOutputs.push_back(std::move(node));
      }
    }

    return state;
  }

} // namespace freebsd_oss

FreebsdOssAudioOps FreebsdOssAudioImpl::defaultOps() {
#ifdef __FreeBSD__
  return FreebsdOssAudioOps{
      .probe = freebsdProbeMixers,
      .setPlayVolume = [](int unit, float volume) { return freebsdSetDevVolume(unit, false, volume); },
      .setPlayMuted = [](int unit, bool muted) { return freebsdSetDevMuted(unit, false, muted); },
      .setRecVolume = [](int unit, float volume) { return freebsdSetDevVolume(unit, true, volume); },
      .setRecMuted = [](int unit, bool muted) { return freebsdSetDevMuted(unit, true, muted); },
      .setDefaultUnit = freebsdSetDefaultUnit,
      .probePulse = defaultProbePulse,
      .setPulseSinkVolume =
          [](std::uint32_t id, std::string_view name, float volume) {
            return runPactlCmd({"pactl", "set-sink-volume", formatPulseTarget(id, name), formatVolumePercent(volume)});
          },
      .setPulseSinkMuted =
          [](std::uint32_t id, std::string_view name, bool muted) {
            return runPactlCmd({"pactl", "set-sink-mute", formatPulseTarget(id, name), muted ? "1" : "0"});
          },
      .setPulseDefaultSink =
          [](std::uint32_t id, std::string_view name) {
            const std::string target = formatPulseTarget(id, name);
            if (!runPactlCmd({"pactl", "set-default-sink", target})) {
              return false;
            }
            moveAllPulseStreams("sink-inputs", "move-sink-input", target);
            if (const auto unit = parseOssOutputUnitFromName(name); unit.has_value()) {
              (void)freebsdSetDefaultUnit(*unit);
            }
            return true;
          },
      .setPulseSourceVolume =
          [](std::uint32_t id, std::string_view name, float volume) {
            return runPactlCmd(
                {"pactl", "set-source-volume", formatPulseTarget(id, name), formatVolumePercent(volume)}
            );
          },
      .setPulseSourceMuted =
          [](std::uint32_t id, std::string_view name, bool muted) {
            return runPactlCmd({"pactl", "set-source-mute", formatPulseTarget(id, name), muted ? "1" : "0"});
          },
      .setPulseDefaultSource =
          [](std::uint32_t id, std::string_view name) {
            const std::string target = formatPulseTarget(id, name);
            if (!runPactlCmd({"pactl", "set-default-source", target})) {
              return false;
            }
            moveAllPulseStreams("source-outputs", "move-source-output", target);
            return true;
          },
      .setPulseStreamVolume =
          [](std::uint32_t id, float volume) {
            return runPactlCmd({"pactl", "set-sink-input-volume", std::to_string(id), formatVolumePercent(volume)});
          },
      .setPulseStreamMuted =
          [](std::uint32_t id, bool muted) {
            return runPactlCmd({"pactl", "set-sink-input-mute", std::to_string(id), muted ? "1" : "0"});
          },
      .movePulseStream =
          [](std::uint32_t streamId, std::uint32_t targetSinkId, std::string_view targetSinkName) {
            return runPactlCmd(
                {"pactl", "move-sink-input", std::to_string(streamId), formatPulseTarget(targetSinkId, targetSinkName)}
            );
          },
      .enablePulseSubscribe = true,
  };
#else
  return FreebsdOssAudioOps{
      .probe = [] { return freebsd_oss::OssProbeResult{}; },
      .setPlayVolume = [](int, float) { return false; },
      .setPlayMuted = [](int, bool) { return false; },
      .setRecVolume = [](int, float) { return false; },
      .setRecMuted = [](int, bool) { return false; },
      .setDefaultUnit = [](int) { return false; },
  };
#endif
}

FreebsdOssAudioImpl::FreebsdOssAudioImpl(FreebsdOssAudioOps ops) : m_ops(std::move(ops)) {
  if (m_ops.pulseSubscribeFd >= 0) {
    m_pulseSubscribeFd = m_ops.pulseSubscribeFd;
  } else if (m_ops.enablePulseSubscribe) {
    startPulseSubscriber();
  }
  refreshFromOps(false);
  m_hasConnected = true;
  m_lastPollAt = std::chrono::steady_clock::now();

  const AudioNode* sink = defaultSink();
  kLog.info(
      "FreeBSD audio active ({} output(s), {} input(s), default output: {})", m_state.sinks.size(),
      m_state.sources.size(), sink != nullptr ? audioDeviceLabel(*sink) : "none"
  );
}

FreebsdOssAudioImpl::~FreebsdOssAudioImpl() { stopPulseSubscriber(); }

void FreebsdOssAudioImpl::startPulseSubscriber() noexcept {
  m_pulseSubscribeBuf.clear();
#ifdef __FreeBSD__
  std::array<int, 2> fds{-1, -1};
  if (::pipe2(fds.data(), O_NONBLOCK | O_CLOEXEC) != 0) {
    return;
  }
  const bool useStdbuf = (::access("/usr/bin/stdbuf", X_OK) == 0);
  const pid_t child = ::fork();
  if (child < 0) {
    (void)::close(fds[0]);
    (void)::close(fds[1]);
    return;
  }
  if (child == 0) {
    (void)::close(fds[0]);
    const int devNull = ::open("/dev/null", O_RDWR);
    if (devNull >= 0) {
      (void)::dup2(devNull, STDIN_FILENO);
      (void)::dup2(devNull, STDERR_FILENO);
      if (devNull > STDERR_FILENO) {
        (void)::close(devNull);
      }
    }
    if (fds[1] != STDOUT_FILENO) {
      (void)::dup2(fds[1], STDOUT_FILENO);
      (void)::close(fds[1]);
    }
    if (useStdbuf) {
      const char* argv[] = {"stdbuf", "-oL", "pactl", "subscribe", nullptr};
      ::execv("/usr/bin/stdbuf", const_cast<char* const*>(argv));
    } else {
      const char* argv[] = {"pactl", "subscribe", nullptr};
      ::execvp("pactl", const_cast<char* const*>(argv));
    }
    ::_exit(127);
  }
  (void)::close(fds[1]);
  m_pulseSubscribeFd = fds[0];
  m_ownsPulseSubscribeFd = true;
  m_pulseSubscribePid = static_cast<std::int64_t>(child);
#endif
}

void FreebsdOssAudioImpl::stopPulseSubscriber() noexcept {
  m_pulseSubscribeBuf.clear();
  if (m_pulseSubscribeFd >= 0) {
    if (m_ownsPulseSubscribeFd) {
      (void)::close(m_pulseSubscribeFd);
    }
    m_pulseSubscribeFd = -1;
    m_ownsPulseSubscribeFd = false;
  }
#ifdef __FreeBSD__
  if (m_pulseSubscribePid > 0) {
    const pid_t pid = static_cast<pid_t>(m_pulseSubscribePid);
    (void)::kill(pid, SIGTERM);
    int st = 0;
    for (int i = 0; i < 10; ++i) {
      const pid_t wr = ::waitpid(pid, &st, WNOHANG);
      if (wr == pid || wr < 0) {
        m_pulseSubscribePid = -1;
        return;
      }
      ::usleep(10000);
    }
    (void)::kill(pid, SIGKILL);
    (void)::waitpid(pid, &st, 0);
    m_pulseSubscribePid = -1;
  }
#endif
}

std::chrono::milliseconds FreebsdOssAudioImpl::activePollInterval() const noexcept {
  return (m_pulseSubscribeFd >= 0) ? kPulseFallbackPollInterval : kOssPollInterval;
}

int FreebsdOssAudioImpl::pollTimeoutMs() const noexcept {
  const auto pollInterval = activePollInterval();
  const auto elapsed = std::chrono::steady_clock::now() - m_lastPollAt;
  if (elapsed >= pollInterval) {
    return 0;
  }
  const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(pollInterval - elapsed);
  return static_cast<int>(std::max<std::chrono::milliseconds::rep>(1, remaining.count()));
}

void FreebsdOssAudioImpl::dispatch() {
  auto pulseEvent = freebsd_oss::PulseSubscribeEventKind::None;
  bool pulseEof = false;
  if (m_pulseSubscribeFd >= 0) {
    std::array<char, 512> buf{};
    for (;;) {
      const ssize_t n = ::read(m_pulseSubscribeFd, buf.data(), buf.size());
      if (n > 0) {
        pulseEvent = freebsd_oss::mergePulseSubscribeEvent(
            pulseEvent,
            freebsd_oss::consumePulseSubscribeChunkKind(
                m_pulseSubscribeBuf, std::string_view(buf.data(), static_cast<std::size_t>(n))
            )
        );
        continue;
      }
      if (n == 0) {
        if (!m_pulseSubscribeBuf.empty()) {
          pulseEvent = freebsd_oss::mergePulseSubscribeEvent(
              pulseEvent, freebsd_oss::classifyPulseSubscribeLine(m_pulseSubscribeBuf)
          );
          m_pulseSubscribeBuf.clear();
        }
        stopPulseSubscriber();
        pulseEof = true;
        break;
      }
      if (errno == EINTR) {
        continue;
      }
      if (errno != EAGAIN && errno != EWOULDBLOCK) {
        stopPulseSubscriber();
      }
      break;
    }
  }
  const auto now = std::chrono::steady_clock::now();
  const bool inControlCooldown = m_lastControlRefreshAt != std::chrono::steady_clock::time_point{}
      && (now - m_lastControlRefreshAt) < kSelfSubscribeCooldown;
  // Self-triggered volume/mute/default changes emit 'change' echoes within kSelfSubscribeCooldown,
  // while 'new'/'remove' topology events (e.g. bsdbluez-applet loading module-oss) must trigger immediately.
  const bool pulseSignaled = pulseEvent == freebsd_oss::PulseSubscribeEventKind::Topology
      || (pulseEvent == freebsd_oss::PulseSubscribeEventKind::Change && !inControlCooldown);
  if (!pulseSignaled && !pulseEof && (now - m_lastPollAt) < activePollInterval()) {
    return;
  }
  m_lastPollAt = now;
  refreshFromOps(true);
}

void FreebsdOssAudioImpl::refreshAfterControlChange() {
  const auto now = std::chrono::steady_clock::now();
  m_lastControlRefreshAt = now;
  m_lastPollAt = now;
  refreshFromOps(true);
}

void FreebsdOssAudioImpl::refreshNow() {
  m_lastPollAt = std::chrono::steady_clock::now();
  refreshFromOps(true);
}

void FreebsdOssAudioImpl::refreshFromOps(bool notifyIfChanged) {
  std::optional<AudioState> pulseState;
  if (m_ops.probePulse) {
    pulseState = m_ops.probePulse();
  }
  AudioState next;
  if (pulseState.has_value()) {
    next = std::move(*pulseState);
  } else {
    const freebsd_oss::OssProbeResult probe = m_ops.probe ? m_ops.probe() : freebsd_oss::OssProbeResult{};
    next = freebsd_oss::buildAudioState(probe, m_selectedSourceUnit);
  }
  if (next == m_state) {
    return;
  }
  m_state = std::move(next);
  ++m_changeSerial;
  if (notifyIfChanged && m_changeCallback) {
    m_changeCallback();
  }
}

const AudioNode* FreebsdOssAudioImpl::findSink(std::uint32_t id) const noexcept {
  for (const auto& sink : m_state.sinks) {
    if (sink.id == id) {
      return &sink;
    }
  }
  return nullptr;
}

const AudioNode* FreebsdOssAudioImpl::findSource(std::uint32_t id) const noexcept {
  for (const auto& source : m_state.sources) {
    if (source.id == id) {
      return &source;
    }
  }
  return nullptr;
}

const AudioNode* FreebsdOssAudioImpl::findProgramOutput(std::uint32_t id) const noexcept {
  for (const auto& stream : m_state.programOutputs) {
    if (stream.id == id) {
      return &stream;
    }
  }
  return nullptr;
}

const AudioNode* FreebsdOssAudioImpl::defaultSink() const noexcept {
  if (m_state.defaultSinkId != 0U) {
    if (const AudioNode* sink = findSink(m_state.defaultSinkId); sink != nullptr) {
      return sink;
    }
  }
  return !m_state.sinks.empty() ? &m_state.sinks.front() : nullptr;
}

const AudioNode* FreebsdOssAudioImpl::defaultSource() const noexcept {
  if (m_state.defaultSourceId != 0U) {
    if (const AudioNode* source = findSource(m_state.defaultSourceId); source != nullptr) {
      return source;
    }
  }
  return !m_state.sources.empty() ? &m_state.sources.front() : nullptr;
}

std::optional<float> FreebsdOssAudioImpl::applySinkVolume(std::uint32_t id, float volume) {
  const AudioNode* sink = findSink(id);
  if (!std::isfinite(volume) || sink == nullptr) {
    return std::nullopt;
  }
  if (id >= freebsd_oss::kPulseSinkIdBase && id < freebsd_oss::kPulseSourceIdBase) {
    if (!m_ops.setPulseSinkVolume) {
      return std::nullopt;
    }
    const float clamped = std::clamp(volume, 0.0F, 1.5F);
    if (!m_ops.setPulseSinkVolume(id - freebsd_oss::kPulseSinkIdBase, sink->name, clamped)) {
      kLog.warn("failed to set PulseAudio sink volume on {}", sink->name);
      return std::nullopt;
    }
    refreshAfterControlChange();
    return clamped;
  }
  const auto unit = freebsd_oss::sinkUnitFromNodeId(id);
  if (!unit.has_value() || !m_ops.setPlayVolume) {
    return std::nullopt;
  }
  const float clamped = std::clamp(volume, 0.0F, 1.0F);
  if (!m_ops.setPlayVolume(*unit, clamped)) {
    kLog.warn("failed to set playback volume on pcm{}", *unit);
    return std::nullopt;
  }
  refreshAfterControlChange();
  return clamped;
}

void FreebsdOssAudioImpl::setSinkVolume(std::uint32_t id, float volume) {
  const std::optional<float> applied = applySinkVolume(id, volume);
  if (applied.has_value() && id == m_state.defaultSinkId && m_state.defaultSinkId != 0U) {
    emitVolumePreview(false, id, *applied);
  }
}

bool FreebsdOssAudioImpl::applySinkMuted(std::uint32_t id, bool muted) {
  const AudioNode* sink = findSink(id);
  if (sink == nullptr) {
    return false;
  }
  if (id >= freebsd_oss::kPulseSinkIdBase && id < freebsd_oss::kPulseSourceIdBase) {
    if (!m_ops.setPulseSinkMuted) {
      return false;
    }
    if (!m_ops.setPulseSinkMuted(id - freebsd_oss::kPulseSinkIdBase, sink->name, muted)) {
      kLog.warn("failed to set PulseAudio sink mute on {}", sink->name);
      return false;
    }
    refreshAfterControlChange();
    return true;
  }
  const auto unit = freebsd_oss::sinkUnitFromNodeId(id);
  if (!unit.has_value() || !m_ops.setPlayMuted) {
    return false;
  }
  if (!m_ops.setPlayMuted(*unit, muted)) {
    kLog.warn("failed to set playback mute on pcm{}", *unit);
    return false;
  }
  refreshAfterControlChange();
  return true;
}

void FreebsdOssAudioImpl::setSinkMuted(std::uint32_t id, bool muted) {
  const AudioNode* sink = findSink(id);
  if (sink == nullptr) {
    return;
  }
  const bool beforeMuted = sink->muted;
  if (!applySinkMuted(id, muted)) {
    return;
  }
  if (beforeMuted != muted && id == m_state.defaultSinkId && m_state.defaultSinkId != 0U) {
    const AudioNode* updated = findSink(id);
    if (updated != nullptr) {
      emitVolumePreview(false, id, updated->volume);
    }
  }
}

void FreebsdOssAudioImpl::setDefaultSink(std::uint32_t id) {
  const AudioNode* sink = findSink(id);
  if (sink == nullptr) {
    return;
  }
  if (id >= freebsd_oss::kPulseSinkIdBase && id < freebsd_oss::kPulseSourceIdBase) {
    if (!m_ops.setPulseDefaultSink) {
      return;
    }
    if (!m_ops.setPulseDefaultSink(id - freebsd_oss::kPulseSinkIdBase, sink->name)) {
      kLog.warn("failed to switch PulseAudio default sink to {}", sink->name);
      return;
    }
    refreshAfterControlChange();
    return;
  }
  const auto unit = freebsd_oss::sinkUnitFromNodeId(id);
  if (!unit.has_value() || !m_ops.setDefaultUnit) {
    return;
  }
  if (!m_ops.setDefaultUnit(*unit)) {
    kLog.warn("failed to switch hw.snd.default_unit to pcm{}", *unit);
    return;
  }
  refreshAfterControlChange();
}

std::optional<float> FreebsdOssAudioImpl::applySourceVolume(std::uint32_t id, float volume) {
  const AudioNode* source = findSource(id);
  if (!std::isfinite(volume) || source == nullptr) {
    return std::nullopt;
  }
  if (id >= freebsd_oss::kPulseSourceIdBase && id < freebsd_oss::kPulseStreamIdBase) {
    if (!m_ops.setPulseSourceVolume) {
      return std::nullopt;
    }
    const float clamped = std::clamp(volume, 0.0F, 1.5F);
    if (!m_ops.setPulseSourceVolume(id - freebsd_oss::kPulseSourceIdBase, source->name, clamped)) {
      kLog.warn("failed to set PulseAudio source volume on {}", source->name);
      return std::nullopt;
    }
    refreshAfterControlChange();
    return clamped;
  }
  const auto unit = freebsd_oss::sourceUnitFromNodeId(id);
  if (!unit.has_value() || !m_ops.setRecVolume) {
    return std::nullopt;
  }
  const float clamped = std::clamp(volume, 0.0F, 1.0F);
  if (!m_ops.setRecVolume(*unit, clamped)) {
    kLog.warn("failed to set capture volume on pcm{}", *unit);
    return std::nullopt;
  }
  refreshAfterControlChange();
  return clamped;
}

void FreebsdOssAudioImpl::setSourceVolume(std::uint32_t id, float volume) {
  const std::optional<float> applied = applySourceVolume(id, volume);
  if (applied.has_value() && id == m_state.defaultSourceId && m_state.defaultSourceId != 0U) {
    emitVolumePreview(true, id, *applied);
  }
}

bool FreebsdOssAudioImpl::applySourceMuted(std::uint32_t id, bool muted) {
  const AudioNode* source = findSource(id);
  if (source == nullptr) {
    return false;
  }
  if (id >= freebsd_oss::kPulseSourceIdBase && id < freebsd_oss::kPulseStreamIdBase) {
    if (!m_ops.setPulseSourceMuted) {
      return false;
    }
    if (!m_ops.setPulseSourceMuted(id - freebsd_oss::kPulseSourceIdBase, source->name, muted)) {
      kLog.warn("failed to set PulseAudio source mute on {}", source->name);
      return false;
    }
    refreshAfterControlChange();
    return true;
  }
  const auto unit = freebsd_oss::sourceUnitFromNodeId(id);
  if (!unit.has_value() || !m_ops.setRecMuted) {
    return false;
  }
  if (!m_ops.setRecMuted(*unit, muted)) {
    kLog.warn("failed to set capture mute on pcm{}", *unit);
    return false;
  }
  refreshAfterControlChange();
  return true;
}

void FreebsdOssAudioImpl::setSourceMuted(std::uint32_t id, bool muted) {
  const AudioNode* source = findSource(id);
  if (source == nullptr) {
    return;
  }
  const bool beforeMuted = source->muted;
  if (!applySourceMuted(id, muted)) {
    return;
  }
  if (beforeMuted != muted && id == m_state.defaultSourceId && m_state.defaultSourceId != 0U) {
    const AudioNode* updated = findSource(id);
    if (updated != nullptr) {
      emitVolumePreview(true, id, updated->volume);
    }
  }
}

void FreebsdOssAudioImpl::setDefaultSource(std::uint32_t id) {
  const AudioNode* source = findSource(id);
  if (source == nullptr) {
    return;
  }
  if (id >= freebsd_oss::kPulseSourceIdBase && id < freebsd_oss::kPulseStreamIdBase) {
    if (!m_ops.setPulseDefaultSource) {
      return;
    }
    if (!m_ops.setPulseDefaultSource(id - freebsd_oss::kPulseSourceIdBase, source->name)) {
      kLog.warn("failed to switch PulseAudio default source to {}", source->name);
      return;
    }
    refreshAfterControlChange();
    return;
  }
  const auto unit = freebsd_oss::sourceUnitFromNodeId(id);
  if (!unit.has_value()) {
    return;
  }
  m_selectedSourceUnit = unit;
  refreshAfterControlChange();
}

void FreebsdOssAudioImpl::setProgramOutputVolume(std::uint32_t id, float volume) {
  if (!std::isfinite(volume) || id < freebsd_oss::kPulseStreamIdBase || findProgramOutput(id) == nullptr) {
    return;
  }
  if (!m_ops.setPulseStreamVolume) {
    return;
  }
  if (!m_ops.setPulseStreamVolume(id - freebsd_oss::kPulseStreamIdBase, std::clamp(volume, 0.0F, 1.5F))) {
    return;
  }
  refreshAfterControlChange();
}

void FreebsdOssAudioImpl::setProgramOutputMuted(std::uint32_t id, bool muted) {
  if (id < freebsd_oss::kPulseStreamIdBase || findProgramOutput(id) == nullptr || !m_ops.setPulseStreamMuted) {
    return;
  }
  if (!m_ops.setPulseStreamMuted(id - freebsd_oss::kPulseStreamIdBase, muted)) {
    return;
  }
  refreshAfterControlChange();
}

void FreebsdOssAudioImpl::moveProgramOutput(std::uint32_t programStreamId, std::uint32_t targetSinkId) {
  if (programStreamId < freebsd_oss::kPulseStreamIdBase
      || findProgramOutput(programStreamId) == nullptr
      || !m_ops.movePulseStream) {
    return;
  }
  const AudioNode* targetSink = (targetSinkId == 0U) ? defaultSink() : findSink(targetSinkId);
  if (targetSink == nullptr || targetSink->id < freebsd_oss::kPulseSinkIdBase) {
    return;
  }
  if (!m_ops.movePulseStream(
          programStreamId - freebsd_oss::kPulseStreamIdBase, targetSink->id - freebsd_oss::kPulseSinkIdBase,
          targetSink->name
      )) {
    return;
  }
  refreshAfterControlChange();
}

void FreebsdOssAudioImpl::setVolume(float volume) {
  const AudioNode* sink = defaultSink();
  if (sink == nullptr) {
    return;
  }
  const std::uint32_t sinkId = sink->id;
  if (const std::optional<float> applied = applySinkVolume(sinkId, volume); applied.has_value()) {
    emitVolumePreview(false, sinkId, *applied);
  }
}

void FreebsdOssAudioImpl::setMuted(bool muted) {
  const AudioNode* sink = defaultSink();
  if (sink == nullptr) {
    return;
  }
  const std::uint32_t sinkId = sink->id;
  const float fallbackVolume = sink->volume;
  if (!applySinkMuted(sinkId, muted)) {
    return;
  }
  const AudioNode* updated = findSink(sinkId);
  emitVolumePreview(false, sinkId, updated != nullptr ? updated->volume : fallbackVolume);
}

void FreebsdOssAudioImpl::setMicVolume(float volume) {
  const AudioNode* source = defaultSource();
  if (source == nullptr) {
    return;
  }
  const std::uint32_t sourceId = source->id;
  if (const std::optional<float> applied = applySourceVolume(sourceId, volume); applied.has_value()) {
    emitVolumePreview(true, sourceId, *applied);
  }
}

void FreebsdOssAudioImpl::setMicMuted(bool muted) {
  const AudioNode* source = defaultSource();
  if (source == nullptr) {
    return;
  }
  const std::uint32_t sourceId = source->id;
  const float fallbackVolume = source->volume;
  if (!applySourceMuted(sourceId, muted)) {
    return;
  }
  const AudioNode* updated = findSource(sourceId);
  emitVolumePreview(true, sourceId, updated != nullptr ? updated->volume : fallbackVolume);
}

void FreebsdOssAudioImpl::emitVolumePreview(bool isInput, std::uint32_t id, float volume) const {
  if (!m_volumePreviewCallback) {
    return;
  }
  const AudioNode* node = isInput ? findSource(id) : findSink(id);
  const bool muted = node != nullptr ? node->muted : false;
  m_volumePreviewCallback(isInput, id, std::clamp(volume, 0.0F, 1.5F), muted);
}

float FreebsdOssAudioImpl::relativeAdjustTarget(
    int gesture, float baseStep, float direction, float current, float maxVolume
) {
  const auto now = std::chrono::steady_clock::now();
  const bool held = m_relativeAdjust.gesture == gesture && (now - m_relativeAdjust.lastAt) <= kVolumeHoldWindow;

  if (held && (now - m_relativeAdjust.lastAt) < kVolumeHoldMinIpcInterval) {
    return m_relativeAdjust.target;
  }

  m_relativeAdjust.gesture = gesture;
  m_relativeAdjust.lastAt = now;

  if (!held) {
    m_relativeAdjust.target = std::clamp(current + direction * baseStep, 0.0F, maxVolume);
    return m_relativeAdjust.target;
  }

  m_relativeAdjust.target = std::clamp(m_relativeAdjust.target + direction * baseStep, 0.0F, maxVolume);
  return m_relativeAdjust.target;
}

void FreebsdOssAudioImpl::registerIpc(IpcService& ipc, const ConfigService& config) {
  // OSS hardware mixers scale linearly to [0, 1]; PulseAudio sinks/sources honor configured overdrive.
  const auto maxVolumeForNode = [&config](const AudioNode* node) {
    const float cfgMax = maxAudioVolume(config.config().audio);
    if (node != nullptr && node->id >= freebsd_oss::kPulseSinkIdBase) {
      return cfgMax;
    }
    return std::min(1.0F, cfgMax);
  };
  const auto maxVolume = [this, maxVolumeForNode] { return maxVolumeForNode(defaultSink()); };
  const auto maxMicVolume = [this, maxVolumeForNode] { return maxVolumeForNode(defaultSource()); };
  const auto* parseVolumeValueError =
      "error: invalid volume value (use percent like 65 or 65%, or normalized like 0.65)\n";
  const auto* parseVolumeStepError = "error: invalid volume step (use percent like 5 or 5%, or normalized like 0.05)\n";

  ipc.bind(
      noctalia::cli::msg::volumeSet, [this, maxVolume, parseVolumeValueError](const std::string& args) -> std::string {
        const auto parts = noctalia::ipc::splitWords(args);
        if (parts.size() != 1) {
          return "error: volume-set requires <value>\n";
        }
        const auto* sink = defaultSink();
        if (sink == nullptr) {
          return "error: no default output\n";
        }
        const auto amount = noctalia::ipc::parseNormalizedOrPercent(parts[0], maxVolume() * 100.0F);
        if (!amount.has_value()) {
          return parseVolumeValueError;
        }
        setVolume(std::clamp(*amount, 0.0F, maxVolume()));
        return "ok\n";
      }
  );

  ipc.bind(
      noctalia::cli::msg::volumeUp, [this, maxVolume, parseVolumeStepError](const std::string& args) -> std::string {
        const auto parts = noctalia::ipc::splitWords(args);
        if (parts.size() > 1) {
          return "error: volume-up accepts at most one optional [step]\n";
        }
        const auto* sink = defaultSink();
        if (sink == nullptr) {
          return "error: no default output\n";
        }
        const auto step = parts.empty() ? std::optional<float>(kVolumeStepDefault)
                                        : noctalia::ipc::parseNormalizedOrPercent(parts[0], maxVolume() * 100.0F);
        if (!step.has_value()) {
          return parseVolumeStepError;
        }
        setVolume(relativeAdjustTarget(1, *step, 1.0F, sink->volume, maxVolume()));
        return "ok\n";
      }
  );

  ipc.bind(
      noctalia::cli::msg::volumeDown, [this, maxVolume, parseVolumeStepError](const std::string& args) -> std::string {
        const auto parts = noctalia::ipc::splitWords(args);
        if (parts.size() > 1) {
          return "error: volume-down accepts at most one optional [step]\n";
        }
        const auto* sink = defaultSink();
        if (sink == nullptr) {
          return "error: no default output\n";
        }
        const auto step = parts.empty() ? std::optional<float>(kVolumeStepDefault)
                                        : noctalia::ipc::parseNormalizedOrPercent(parts[0], maxVolume() * 100.0F);
        if (!step.has_value()) {
          return parseVolumeStepError;
        }
        setVolume(relativeAdjustTarget(2, *step, -1.0F, sink->volume, maxVolume()));
        return "ok\n";
      }
  );

  ipc.bind(noctalia::cli::msg::volumeMute, [this](const std::string&) -> std::string {
    const auto* sink = defaultSink();
    if (sink == nullptr) {
      return "error: no default output\n";
    }
    setMuted(!sink->muted);
    return "ok\n";
  });

  ipc.bind(
      noctalia::cli::msg::micVolumeSet,
      [this, maxMicVolume, parseVolumeValueError](const std::string& args) -> std::string {
        const auto parts = noctalia::ipc::splitWords(args);
        if (parts.size() != 1) {
          return "error: mic-volume-set requires <value>\n";
        }
        const auto* source = defaultSource();
        if (source == nullptr) {
          return "error: no default input\n";
        }
        const auto amount = noctalia::ipc::parseNormalizedOrPercent(parts[0], maxMicVolume() * 100.0F);
        if (!amount.has_value()) {
          return parseVolumeValueError;
        }
        setMicVolume(std::clamp(*amount, 0.0F, maxMicVolume()));
        return "ok\n";
      }
  );

  ipc.bind(
      noctalia::cli::msg::micVolumeUp,
      [this, maxMicVolume, parseVolumeStepError](const std::string& args) -> std::string {
        const auto parts = noctalia::ipc::splitWords(args);
        if (parts.size() > 1) {
          return "error: mic-volume-up accepts at most one optional [step]\n";
        }
        const auto* source = defaultSource();
        if (source == nullptr) {
          return "error: no default input\n";
        }
        const auto step = parts.empty() ? std::optional<float>(kVolumeStepDefault)
                                        : noctalia::ipc::parseNormalizedOrPercent(parts[0], maxMicVolume() * 100.0F);
        if (!step.has_value()) {
          return parseVolumeStepError;
        }
        setMicVolume(relativeAdjustTarget(3, *step, 1.0F, source->volume, maxMicVolume()));
        return "ok\n";
      }
  );

  ipc.bind(
      noctalia::cli::msg::micVolumeDown,
      [this, maxMicVolume, parseVolumeStepError](const std::string& args) -> std::string {
        const auto parts = noctalia::ipc::splitWords(args);
        if (parts.size() > 1) {
          return "error: mic-volume-down accepts at most one optional [step]\n";
        }
        const auto* source = defaultSource();
        if (source == nullptr) {
          return "error: no default input\n";
        }
        const auto step = parts.empty() ? std::optional<float>(kVolumeStepDefault)
                                        : noctalia::ipc::parseNormalizedOrPercent(parts[0], maxMicVolume() * 100.0F);
        if (!step.has_value()) {
          return parseVolumeStepError;
        }
        setMicVolume(relativeAdjustTarget(4, *step, -1.0F, source->volume, maxMicVolume()));
        return "ok\n";
      }
  );

  ipc.bind(noctalia::cli::msg::micMute, [this](const std::string&) -> std::string {
    const auto* source = defaultSource();
    if (source == nullptr) {
      return "error: no default input\n";
    }
    setMicMuted(!source->muted);
    return "ok\n";
  });
}
