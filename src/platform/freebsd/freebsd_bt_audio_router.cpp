#include "platform/freebsd/freebsd_bt_audio_router.h"

#include "core/log.h"
#include "system/process.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <format>
#include <nlohmann/json.hpp>
#include <ranges>
#include <string>
#include <string_view>
#include <unistd.h>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

  constexpr Logger kLog("audio.bt");
  constexpr auto kPactlTimeout = std::chrono::milliseconds(1500);

  [[nodiscard]] std::string_view trimAscii(std::string_view sv) noexcept {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front())) != 0) {
      sv.remove_prefix(1);
    }
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back())) != 0) {
      sv.remove_suffix(1);
    }
    return sv;
  }

  [[nodiscard]] std::optional<std::uint32_t> parseUint32(std::string_view sv) noexcept {
    sv = trimAscii(sv);
    if (sv.empty()) {
      return std::nullopt;
    }
    std::uint32_t val = 0;
    const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), val);
    if (ec != std::errc{} || ptr != sv.data() + sv.size()) {
      return std::nullopt;
    }
    return val;
  }

  [[nodiscard]] std::string unquoteTokenValue(std::string_view sv) {
    if (sv.size() >= 2 && ((sv.front() == '"' && sv.back() == '"') || (sv.front() == '\'' && sv.back() == '\''))) {
      sv.remove_prefix(1);
      sv.remove_suffix(1);
    }
    std::string out;
    out.reserve(sv.size());
    for (std::size_t i = 0; i < sv.size(); ++i) {
      if (sv[i] == '\\' && i + 1 < sv.size()) {
        out.push_back(sv[i + 1]);
        ++i;
        continue;
      }
      out.push_back(sv[i]);
    }
    return out;
  }

  [[nodiscard]] std::vector<std::string_view> splitPulseArgTokens(std::string_view text) {
    std::vector<std::string_view> tokens;
    std::size_t i = 0;
    const std::size_t n = text.size();
    while (i < n) {
      while (i < n && std::isspace(static_cast<unsigned char>(text[i])) != 0) {
        ++i;
      }
      if (i >= n) {
        break;
      }
      const std::size_t start = i;
      char quote = '\0';
      while (i < n) {
        const char ch = text[i];
        if (quote != '\0') {
          if (ch == '\\' && i + 1 < n) {
            i += 2;
            continue;
          }
          if (ch == quote) {
            quote = '\0';
          }
          ++i;
          continue;
        }
        if (ch == '"' || ch == '\'') {
          quote = ch;
          ++i;
          continue;
        }
        if (std::isspace(static_cast<unsigned char>(ch)) != 0) {
          break;
        }
        ++i;
      }
      tokens.push_back(text.substr(start, i - start));
    }
    return tokens;
  }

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

  [[nodiscard]] std::optional<std::uint32_t>
  findNodeIndex(const std::vector<freebsd_bt_audio::PulseNodeInfo>& nodes, std::string_view name) noexcept {
    for (const auto& node : nodes) {
      if (node.name == name) {
        return node.index;
      }
    }
    return std::nullopt;
  }

  [[nodiscard]] bool
  hasNodeWithName(const std::vector<freebsd_bt_audio::PulseNodeInfo>& nodes, std::string_view name) noexcept {
    return findNodeIndex(nodes, name).has_value();
  }

  [[nodiscard]] bool defaultQueryCheckDeviceAccessible(const std::string& path) {
    return ::access(path.c_str(), R_OK | W_OK) == 0;
  }

  [[nodiscard]] freebsd_bt_audio::PulseSnapshot defaultQueryPulse() {
    const auto infoRes = process::runSyncWithTimeout({"pactl", "--format=json", "info"}, kPactlTimeout);
    if (!infoRes) {
      return {};
    }
    const auto modulesRes = process::runSyncWithTimeout({"pactl", "list", "short", "modules"}, kPactlTimeout);
    const auto sinksRes = process::runSyncWithTimeout({"pactl", "--format=json", "list", "sinks"}, kPactlTimeout);
    const auto sourcesRes = process::runSyncWithTimeout({"pactl", "--format=json", "list", "sources"}, kPactlTimeout);
    if (!modulesRes || !sinksRes || !sourcesRes) {
      return {};
    }
    const auto sinkInputsRes =
        process::runSyncWithTimeout({"pactl", "--format=json", "list", "sink-inputs"}, kPactlTimeout);
    const auto sourceOutputsRes =
        process::runSyncWithTimeout({"pactl", "--format=json", "list", "source-outputs"}, kPactlTimeout);
    return freebsd_bt_audio::parsePulseSnapshot(
        infoRes.out, modulesRes.out, false, sinksRes.out, sourcesRes.out,
        sinkInputsRes ? std::string_view(sinkInputsRes.out) : std::string_view("[]"),
        sourceOutputsRes ? std::string_view(sourceOutputsRes.out) : std::string_view("[]")
    );
  }

  [[nodiscard]] bool defaultRunPactl(const std::vector<std::string>& args) {
    const auto res = process::runSyncWithTimeout(args, kPactlTimeout);
    if (!res) {
      kLog.debug("pactl command failed (exit={}): {}", res.exitCode, args.empty() ? "" : args.front());
      return false;
    }
    return true;
  }

} // namespace

namespace freebsd_bt_audio {

  std::string sanitizePulseDescription(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    bool prevSpace = true;
    for (const char rawCh : text) {
      const auto ch = static_cast<unsigned char>(rawCh);
      if (ch < 0x20U || ch == 0x7FU || ch == '\'' || ch == '"' || ch == '\\' || std::isspace(ch) != 0) {
        if (!prevSpace) {
          out.push_back(' ');
          prevSpace = true;
        }
        continue;
      }
      out.push_back(rawCh);
      prevSpace = false;
    }
    while (!out.empty() && out.back() == ' ') {
      out.pop_back();
    }
    if (out.empty()) {
      return "Bluetooth Audio";
    }
    return out;
  }

  bool isValidOssDevicePath(std::string_view path) noexcept {
    if (!path.starts_with("/dev/") || path.size() <= 5U) {
      return false;
    }
    return std::ranges::none_of(path, [](char rawCh) noexcept {
      const auto ch = static_cast<unsigned char>(rawCh);
      return ch < 0x20U || ch == 0x7FU || ch == '"' || ch == '\'' || ch == '\\' || std::isspace(ch) != 0;
    });
  }

  PulseModuleArgs parseOssModuleArgs(std::string_view argument) {
    PulseModuleArgs args;
    for (const std::string_view token : splitPulseArgTokens(argument)) {
      const std::size_t eqPos = token.find('=');
      if (eqPos == std::string_view::npos || eqPos == 0U) {
        continue;
      }
      const std::string_view key = token.substr(0, eqPos);
      std::string val = unquoteTokenValue(token.substr(eqPos + 1));
      if (key == "device") {
        args.device = std::move(val);
      } else if (key == "sink_name") {
        args.sinkName = std::move(val);
      } else if (key == "source_name") {
        args.sourceName = std::move(val);
      } else if (key == "record") {
        args.record = std::move(val);
      } else if (key == "rate") {
        args.rate = std::move(val);
      } else if (key == "channels") {
        args.channels = std::move(val);
      } else if (key == "sink_properties") {
        args.sinkProperties = std::move(val);
      } else if (key == "source_properties") {
        args.sourceProperties = std::move(val);
      }
    }
    return args;
  }

  std::vector<PulseModuleInfo> parsePulseModulesJson(std::string_view jsonText) {
    std::vector<PulseModuleInfo> result;
    const auto arr = nlohmann::json::parse(jsonText, nullptr, false);
    if (!arr.is_array()) {
      return result;
    }
    for (const auto& item : arr) {
      if (!item.is_object() || !item.contains("index") || !item["index"].is_number_integer()) {
        continue;
      }
      const auto rawIdx = item["index"].get<std::int64_t>();
      if (rawIdx < 0) {
        continue;
      }
      PulseModuleInfo mod;
      mod.index = static_cast<std::uint32_t>(rawIdx);
      if (item.contains("name") && item["name"].is_string()) {
        mod.name = item["name"].get<std::string>();
      }
      if (item.contains("argument") && item["argument"].is_string()) {
        mod.argument = item["argument"].get<std::string>();
      } else if (item.contains("args") && item["args"].is_string()) {
        mod.argument = item["args"].get<std::string>();
      }
      if (mod.name == "module-oss") {
        mod.parsedOssArgs = parseOssModuleArgs(mod.argument);
      }
      result.push_back(std::move(mod));
    }
    return result;
  }

  std::vector<PulseModuleInfo> parsePulseModulesShort(std::string_view shortText) {
    std::vector<PulseModuleInfo> result;
    std::size_t pos = 0;
    while (pos < shortText.size()) {
      const std::size_t nl = shortText.find('\n', pos);
      std::string_view line = nl == std::string_view::npos ? shortText.substr(pos) : shortText.substr(pos, nl - pos);
      pos = nl == std::string_view::npos ? shortText.size() : nl + 1;

      if (!line.empty() && line.back() == '\r') {
        line.remove_suffix(1);
      }
      if (trimAscii(line).empty()) {
        continue;
      }
      const std::size_t tab1 = line.find('\t');
      if (tab1 == std::string_view::npos) {
        continue;
      }
      const auto idx = parseUint32(line.substr(0, tab1));
      if (!idx.has_value()) {
        continue;
      }
      const std::size_t tab2 = line.find('\t', tab1 + 1);
      PulseModuleInfo mod;
      mod.index = *idx;
      if (tab2 == std::string_view::npos) {
        mod.name = std::string(trimAscii(line.substr(tab1 + 1)));
      } else {
        mod.name = std::string(trimAscii(line.substr(tab1 + 1, tab2 - (tab1 + 1))));
        mod.argument = std::string(trimAscii(line.substr(tab2 + 1)));
      }
      if (mod.name == "module-oss") {
        mod.parsedOssArgs = parseOssModuleArgs(mod.argument);
      }
      result.push_back(std::move(mod));
    }
    return result;
  }

  PulseSnapshot parsePulseSnapshot(
      std::string_view infoJson, std::string_view modulesText, bool modulesIsJson, std::string_view sinksJson,
      std::string_view sourcesJson, std::string_view sinkInputsJson, std::string_view sourceOutputsJson
  ) {
    const auto infoObj = nlohmann::json::parse(infoJson, nullptr, false);
    const auto sinksArr = nlohmann::json::parse(sinksJson, nullptr, false);
    const auto sourcesArr = nlohmann::json::parse(sourcesJson, nullptr, false);
    if (!infoObj.is_object() || !sinksArr.is_array() || !sourcesArr.is_array()) {
      return {};
    }

    PulseSnapshot snap;
    snap.available = true;
    if (infoObj.contains("default_sink_name") && infoObj["default_sink_name"].is_string()) {
      snap.defaultSinkName = infoObj["default_sink_name"].get<std::string>();
    }
    if (infoObj.contains("default_source_name") && infoObj["default_source_name"].is_string()) {
      snap.defaultSourceName = infoObj["default_source_name"].get<std::string>();
    }

    snap.modules = modulesIsJson ? parsePulseModulesJson(modulesText) : parsePulseModulesShort(modulesText);

    for (const auto& item : sinksArr) {
      if (!item.is_object() || !item.contains("index") || !item["index"].is_number_integer()) {
        continue;
      }
      const auto rawIdx = item["index"].get<std::int64_t>();
      if (rawIdx < 0) {
        continue;
      }
      PulseNodeInfo node;
      node.index = static_cast<std::uint32_t>(rawIdx);
      if (item.contains("name") && item["name"].is_string()) {
        node.name = item["name"].get<std::string>();
      }
      snap.sinks.push_back(std::move(node));
    }

    for (const auto& item : sourcesArr) {
      if (!item.is_object() || !item.contains("index") || !item["index"].is_number_integer()) {
        continue;
      }
      const auto rawIdx = item["index"].get<std::int64_t>();
      if (rawIdx < 0) {
        continue;
      }
      PulseNodeInfo node;
      node.index = static_cast<std::uint32_t>(rawIdx);
      if (item.contains("name") && item["name"].is_string()) {
        node.name = item["name"].get<std::string>();
      }
      const nlohmann::json& props = item.contains("properties") ? item["properties"] : nlohmann::json{};
      const std::string devClass = jsonPropString(props, "device.class");
      node.isMonitor = (devClass == "monitor" || node.name.ends_with(".monitor"));
      snap.sources.push_back(std::move(node));
    }

    auto parseStreams = [](std::string_view jsonText, std::string_view targetKey) {
      std::vector<PulseStreamInfo> out;
      const auto arr = nlohmann::json::parse(jsonText.empty() ? "[]" : jsonText, nullptr, false);
      if (!arr.is_array()) {
        return out;
      }
      for (const auto& item : arr) {
        if (!item.is_object() || !item.contains("index") || !item["index"].is_number_integer()) {
          continue;
        }
        const auto rawIdx = item["index"].get<std::int64_t>();
        if (rawIdx < 0) {
          continue;
        }
        PulseStreamInfo stream;
        stream.index = static_cast<std::uint32_t>(rawIdx);
        const std::string keyStr(targetKey);
        if (item.contains(keyStr) && item[keyStr].is_number_integer()) {
          const auto targetRaw = item[keyStr].get<std::int64_t>();
          if (targetRaw >= 0) {
            stream.targetIndex = static_cast<std::uint32_t>(targetRaw);
            stream.hasTargetIndex = true;
          }
        }
        out.push_back(stream);
      }
      return out;
    };

    snap.sinkInputs = parseStreams(sinkInputsJson, "sink");
    snap.sourceOutputs = parseStreams(sourceOutputsJson, "source");
    return snap;
  }

  bool isBsdBluezModule(const PulseModuleInfo& mod) noexcept {
    if (mod.name != "module-oss") {
      return false;
    }
    return mod.parsedOssArgs.sinkName == kBtSinkName || mod.parsedOssArgs.sourceName == kBtSourceName;
  }

  bool moduleMatchesTarget(const PulseModuleInfo& mod, std::string_view profile, std::string_view dspDevice) noexcept {
    if (mod.name != "module-oss" || dspDevice.empty()) {
      return false;
    }
    if (mod.parsedOssArgs.sinkName != kBtSinkName || mod.parsedOssArgs.device != dspDevice) {
      return false;
    }
    if (profile == "a2dp_sink") {
      return mod.parsedOssArgs.record == "0" && mod.parsedOssArgs.sourceName.empty();
    }
    if (profile == "hfp_hf") {
      return mod.parsedOssArgs.sourceName == kBtSourceName && mod.parsedOssArgs.record != "0";
    }
    return false;
  }

  std::vector<std::string> buildModuleOssLoadArgs(const BluetoothDeviceInfo& device) {
    std::vector<std::string> args{
        "pactl",
        "load-module",
        "module-oss",
        std::format("device={}", device.audioDspDevice),
        std::format("sink_name={}", kBtSinkName),
    };
    if (device.activeAudioProfile == "a2dp_sink") {
      args.emplace_back("record=0");
    } else if (device.activeAudioProfile == "hfp_hf") {
      args.push_back(std::format("source_name={}", kBtSourceName));
    }
    if (device.audioSampleRate > 0U) {
      args.push_back(std::format("rate={}", device.audioSampleRate));
    }
    if (device.audioChannels > 0U) {
      args.push_back(std::format("channels={}", device.audioChannels));
    }
    const std::string desc = sanitizePulseDescription(device.alias);
    args.push_back(std::format("sink_properties='device.description=\"{}\"'", desc));
    if (device.activeAudioProfile == "hfp_hf") {
      args.push_back(std::format("source_properties='device.description=\"{}\"'", desc));
    }
    return args;
  }

  const BluetoothDeviceInfo* selectTargetAudioDevice(std::span<const BluetoothDeviceInfo> devices) noexcept {
    for (const auto& dev : devices) {
      if (!dev.connected || dev.availableAudioProfiles.empty()) {
        continue;
      }
      if (dev.activeAudioProfile != "a2dp_sink" && dev.activeAudioProfile != "hfp_hf") {
        continue;
      }
      if (!isValidOssDevicePath(dev.audioDspDevice)) {
        continue;
      }
      return &dev;
    }
    return nullptr;
  }

  std::string resolveFallbackSink(const PulseSnapshot& snap, std::string_view savedSink) {
    if (!snap.defaultSinkName.empty()
        && snap.defaultSinkName != kBtSinkName
        && hasNodeWithName(snap.sinks, snap.defaultSinkName)) {
      return snap.defaultSinkName;
    }
    if (!savedSink.empty() && savedSink != kBtSinkName && hasNodeWithName(snap.sinks, savedSink)) {
      return std::string(savedSink);
    }
    for (const auto& sink : snap.sinks) {
      if (!sink.name.empty() && sink.name != kBtSinkName) {
        return sink.name;
      }
    }
    return {};
  }

  std::string resolveFallbackSource(const PulseSnapshot& snap, std::string_view savedSource) {
    if (!snap.defaultSourceName.empty()
        && snap.defaultSourceName != kBtSourceName
        && !snap.defaultSourceName.ends_with(".monitor")) {
      for (const auto& src : snap.sources) {
        if (src.name == snap.defaultSourceName && !src.isMonitor) {
          return snap.defaultSourceName;
        }
      }
    }
    if (!savedSource.empty() && savedSource != kBtSourceName && !savedSource.ends_with(".monitor")) {
      for (const auto& src : snap.sources) {
        if (src.name == savedSource && !src.isMonitor) {
          return std::string(savedSource);
        }
      }
    }
    for (const auto& src : snap.sources) {
      if (!src.name.empty() && !src.isMonitor && src.name != kBtSourceName) {
        return src.name;
      }
    }
    return {};
  }

} // namespace freebsd_bt_audio

FreebsdBluetoothAudioOps FreebsdBluetoothAudioRouter::defaultOps(std::function<void()> onTopologyChanged) {
  return FreebsdBluetoothAudioOps{
      .queryPulse = defaultQueryPulse,
      .runPactl = defaultRunPactl,
      .checkDeviceAccessible = defaultQueryCheckDeviceAccessible,
      .onTopologyChanged = std::move(onTopologyChanged),
  };
}

FreebsdBluetoothAudioRouter::FreebsdBluetoothAudioRouter() : m_ops(defaultOps()) {}

FreebsdBluetoothAudioRouter::FreebsdBluetoothAudioRouter(FreebsdBluetoothAudioOps ops) : m_ops(std::move(ops)) {}

FreebsdBluetoothAudioRouter::~FreebsdBluetoothAudioRouter() { cancelPendingTransition(); }

std::optional<FreebsdBluetoothAudioRouter::TargetRoute>
FreebsdBluetoothAudioRouter::makeTargetRoute(const BluetoothDeviceInfo* dev) {
  if (dev == nullptr) {
    return std::nullopt;
  }
  return TargetRoute{
      .key =
          RouteKey{
              .devicePath = dev->path,
              .profile = dev->activeAudioProfile,
              .dspDevice = dev->audioDspDevice,
              .codec = dev->activeAudioCodec,
          },
      .device = *dev,
  };
}

void FreebsdBluetoothAudioRouter::syncDevices(std::span<const BluetoothDeviceInfo> devices) {
  const BluetoothDeviceInfo* targetDev = freebsd_bt_audio::selectTargetAudioDevice(devices);
  std::optional<TargetRoute> nextTarget = makeTargetRoute(targetDev);

  if (m_codecSwitchPending) {
    const bool anyA2dpConnected = std::ranges::any_of(devices, [](const BluetoothDeviceInfo& dev) noexcept {
      return dev.connected && dev.activeAudioProfile == "a2dp_sink";
    });
    if (anyA2dpConnected) {
      m_lastTargetSnapshot = std::move(nextTarget);
      return;
    }
    m_codecSwitchPending = false;
  }

  if (m_pendingTransition) {
    if (nextTarget.has_value() && m_pendingRouteKey.has_value() && nextTarget->key.sameEndpoint(*m_pendingRouteKey)) {
      m_lastTargetSnapshot = std::move(nextTarget);
      return;
    }
  } else if (m_hasInitialSync && nextTarget == m_lastTargetSnapshot) {
    return;
  }

  m_hasInitialSync = true;
  m_lastTargetSnapshot = std::move(nextTarget);
  reconcileTarget(m_lastTargetSnapshot);
}

void FreebsdBluetoothAudioRouter::prepareForCodecSwitch(const BluetoothDeviceInfo& device) {
  if (device.activeAudioProfile != "a2dp_sink") {
    return;
  }
  cancelPendingTransition();
  m_codecSwitchPending = true;
  m_needSettleOnNextAttach = true;
  m_attachedRoute.reset();

  if (!m_ops.queryPulse || !m_ops.runPactl) {
    return;
  }
  const freebsd_bt_audio::PulseSnapshot snap = m_ops.queryPulse();
  if (!snap.available) {
    return;
  }
  saveNonBtDefaults(snap);
  const bool hasBtModules = std::ranges::any_of(snap.modules, freebsd_bt_audio::isBsdBluezModule);
  if (hasBtModules || snap.defaultSinkName == freebsd_bt_audio::kBtSinkName) {
    if (detachAndRestore(snap, false) && m_ops.onTopologyChanged) {
      m_ops.onTopologyChanged();
    }
  }
}

void FreebsdBluetoothAudioRouter::onCodecSwitchCompleted(std::span<const BluetoothDeviceInfo> devices) {
  m_codecSwitchPending = false;
  m_hasInitialSync = true;
  m_lastTargetSnapshot = makeTargetRoute(freebsd_bt_audio::selectTargetAudioDevice(devices));
  reconcileTarget(m_lastTargetSnapshot);
}

void FreebsdBluetoothAudioRouter::saveNonBtDefaults(const freebsd_bt_audio::PulseSnapshot& snap) {
  if (!snap.defaultSinkName.empty() && snap.defaultSinkName != freebsd_bt_audio::kBtSinkName) {
    m_savedDefaultSink = snap.defaultSinkName;
  }
  if (!snap.defaultSourceName.empty()
      && snap.defaultSourceName != freebsd_bt_audio::kBtSourceName
      && !snap.defaultSourceName.ends_with(".monitor")) {
    const bool isMonitor = std::ranges::any_of(snap.sources, [&](const freebsd_bt_audio::PulseNodeInfo& src) {
      return src.name == snap.defaultSourceName && src.isMonitor;
    });
    if (!isMonitor) {
      m_savedDefaultSource = snap.defaultSourceName;
    }
  }
}

bool FreebsdBluetoothAudioRouter::detachAndRestore(
    const freebsd_bt_audio::PulseSnapshot& snap, bool clearSavedDefaults
) {
  if (!m_ops.runPactl) {
    return false;
  }

  std::vector<std::uint32_t> btModuleIndices;
  bool hasBtSourceModule = false;
  for (const auto& mod : snap.modules) {
    if (!freebsd_bt_audio::isBsdBluezModule(mod)) {
      continue;
    }
    btModuleIndices.push_back(mod.index);
    if (mod.parsedOssArgs.sourceName == freebsd_bt_audio::kBtSourceName) {
      hasBtSourceModule = true;
    }
  }

  const bool hasBtSink = !btModuleIndices.empty()
      || snap.defaultSinkName == freebsd_bt_audio::kBtSinkName
      || hasNodeWithName(snap.sinks, freebsd_bt_audio::kBtSinkName);
  const bool hasBtSource = hasBtSourceModule
      || snap.defaultSourceName == freebsd_bt_audio::kBtSourceName
      || hasNodeWithName(snap.sources, freebsd_bt_audio::kBtSourceName);

  const std::string fallbackSink = freebsd_bt_audio::resolveFallbackSink(snap, m_savedDefaultSink);
  const std::string fallbackSource = freebsd_bt_audio::resolveFallbackSource(snap, m_savedDefaultSource);
  const std::optional<std::uint32_t> fallbackSinkIdx = findNodeIndex(snap.sinks, fallbackSink);
  const std::optional<std::uint32_t> fallbackSourceIdx = findNodeIndex(snap.sources, fallbackSource);

  std::unordered_set<std::uint32_t> monitorSourceIndices;
  for (const auto& src : snap.sources) {
    if (src.isMonitor) {
      monitorSourceIndices.insert(src.index);
    }
  }

  bool changed = false;

  // 1. Move active streams back to the fallback sink/source BEFORE unloading module-oss.
  if (hasBtSink && !fallbackSink.empty()) {
    for (const auto& si : snap.sinkInputs) {
      if (fallbackSinkIdx.has_value() && si.hasTargetIndex && si.targetIndex == *fallbackSinkIdx) {
        continue;
      }
      if (m_ops.runPactl({"pactl", "move-sink-input", std::to_string(si.index), fallbackSink})) {
        changed = true;
      }
    }
  }
  if (hasBtSource && !fallbackSource.empty()) {
    for (const auto& so : snap.sourceOutputs) {
      if (so.hasTargetIndex && monitorSourceIndices.contains(so.targetIndex)) {
        continue;
      }
      if (fallbackSourceIdx.has_value() && so.hasTargetIndex && so.targetIndex == *fallbackSourceIdx) {
        continue;
      }
      if (m_ops.runPactl({"pactl", "move-source-output", std::to_string(so.index), fallbackSource})) {
        changed = true;
      }
    }
  }

  // 2. Restore default sink/source before unloading.
  if (!fallbackSink.empty() && snap.defaultSinkName == freebsd_bt_audio::kBtSinkName) {
    if (m_ops.runPactl({"pactl", "set-default-sink", fallbackSink})) {
      changed = true;
    }
  }
  if (!fallbackSource.empty() && snap.defaultSourceName == freebsd_bt_audio::kBtSourceName) {
    if (m_ops.runPactl({"pactl", "set-default-source", fallbackSource})) {
      changed = true;
    }
  }

  // 3. Unload old bsdbluez_headset module(s).
  for (const std::uint32_t modIdx : btModuleIndices) {
    if (m_ops.runPactl({"pactl", "unload-module", std::to_string(modIdx)})) {
      changed = true;
    }
  }

  if (clearSavedDefaults) {
    m_savedDefaultSink.clear();
    m_savedDefaultSource.clear();
  }
  return changed;
}

bool FreebsdBluetoothAudioRouter::routeStreamsToBt(
    const freebsd_bt_audio::PulseSnapshot& snap, std::string_view profile, bool forceDefaultAndStreams
) {
  if (!m_ops.runPactl) {
    return false;
  }
  bool changed = false;

  const std::optional<std::uint32_t> btSinkIdx = findNodeIndex(snap.sinks, freebsd_bt_audio::kBtSinkName);
  const std::optional<std::uint32_t> btSourceIdx = findNodeIndex(snap.sources, freebsd_bt_audio::kBtSourceName);

  if (forceDefaultAndStreams) {
    if (snap.defaultSinkName != freebsd_bt_audio::kBtSinkName) {
      if (m_ops.runPactl({"pactl", "set-default-sink", std::string(freebsd_bt_audio::kBtSinkName)})) {
        changed = true;
      }
    }
    for (const auto& si : snap.sinkInputs) {
      if (btSinkIdx.has_value() && si.hasTargetIndex && si.targetIndex == *btSinkIdx) {
        continue;
      }
      if (m_ops.runPactl(
              {"pactl", "move-sink-input", std::to_string(si.index), std::string(freebsd_bt_audio::kBtSinkName)}
          )) {
        changed = true;
      }
    }
  }

  if (profile == "hfp_hf") {
    if (forceDefaultAndStreams) {
      if (snap.defaultSourceName != freebsd_bt_audio::kBtSourceName) {
        if (m_ops.runPactl({"pactl", "set-default-source", std::string(freebsd_bt_audio::kBtSourceName)})) {
          changed = true;
        }
      }
      std::unordered_set<std::uint32_t> monitorSourceIndices;
      for (const auto& src : snap.sources) {
        if (src.isMonitor) {
          monitorSourceIndices.insert(src.index);
        }
      }
      for (const auto& so : snap.sourceOutputs) {
        if (so.hasTargetIndex && monitorSourceIndices.contains(so.targetIndex)) {
          continue;
        }
        if (btSourceIdx.has_value() && so.hasTargetIndex && so.targetIndex == *btSourceIdx) {
          continue;
        }
        if (m_ops.runPactl(
                {"pactl", "move-source-output", std::to_string(so.index), std::string(freebsd_bt_audio::kBtSourceName)}
            )) {
          changed = true;
        }
      }
    }
  } else if (profile == "a2dp_sink" && snap.defaultSourceName == freebsd_bt_audio::kBtSourceName) {
    const std::string fallbackSource = freebsd_bt_audio::resolveFallbackSource(snap, m_savedDefaultSource);
    if (!fallbackSource.empty() && m_ops.runPactl({"pactl", "set-default-source", fallbackSource})) {
      changed = true;
    }
  }

  return changed;
}

void FreebsdBluetoothAudioRouter::scheduleAsyncStep(std::chrono::milliseconds delay, std::function<void()> callback) {
  m_pendingTransition = true;
  if (m_ops.scheduleTimer) {
    m_ops.scheduleTimer(delay, std::move(callback));
  } else {
    m_timer.start(delay, std::move(callback));
  }
}

void FreebsdBluetoothAudioRouter::cancelPendingTransition() {
  ++m_transitionGeneration;
  m_pendingTransition = false;
  m_pendingRouteKey.reset();
  if (m_ops.cancelTimer) {
    m_ops.cancelTimer();
  } else {
    m_timer.stop();
  }
}

void FreebsdBluetoothAudioRouter::reconcileTarget(const std::optional<TargetRoute>& nextTarget) {
  if (!m_ops.queryPulse || !m_ops.runPactl) {
    return;
  }

  cancelPendingTransition();

  if (!nextTarget.has_value()) {
    const freebsd_bt_audio::PulseSnapshot snap = m_ops.queryPulse();
    m_needSettleOnNextAttach = false;
    if (!snap.available) {
      m_attachedRoute.reset();
      return;
    }
    const bool hasBtModules = std::ranges::any_of(snap.modules, freebsd_bt_audio::isBsdBluezModule);
    const bool needsTeardown = hasBtModules
        || snap.defaultSinkName == freebsd_bt_audio::kBtSinkName
        || snap.defaultSourceName == freebsd_bt_audio::kBtSourceName;
    if (!needsTeardown) {
      m_attachedRoute.reset();
      return;
    }
    const bool changed = detachAndRestore(snap, true);
    m_attachedRoute.reset();
    if (changed && m_ops.onTopologyChanged) {
      m_ops.onTopologyChanged();
    }
    return;
  }

  const freebsd_bt_audio::PulseSnapshot snap = m_ops.queryPulse();
  if (!snap.available) {
    return;
  }

  std::vector<const freebsd_bt_audio::PulseModuleInfo*> btModules;
  for (const auto& mod : snap.modules) {
    if (freebsd_bt_audio::isBsdBluezModule(mod)) {
      btModules.push_back(&mod);
    }
  }

  const bool externalCodecChange = m_attachedRoute.has_value()
      && m_attachedRoute->devicePath == nextTarget->key.devicePath
      && m_attachedRoute->profile == "a2dp_sink"
      && nextTarget->key.profile == "a2dp_sink"
      && !m_attachedRoute->codec.empty()
      && !nextTarget->key.codec.empty()
      && m_attachedRoute->codec != nextTarget->key.codec;

  if (!externalCodecChange
      && btModules.size() == 1U
      && freebsd_bt_audio::moduleMatchesTarget(*btModules[0], nextTarget->key.profile, nextTarget->key.dspDevice)) {
    // Already loaded with matching device & mode (e.g. by bsdbluez-applet): do not unload/reload.
    m_needSettleOnNextAttach = false;
    saveNonBtDefaults(snap);
    RouteKey effectiveRoute = nextTarget->key;
    if (effectiveRoute.codec.empty() && m_attachedRoute.has_value() && m_attachedRoute->sameEndpoint(nextTarget->key)) {
      // Preserve last known codec across transient empty updates so "aac" -> "" -> "sbc" still reloads.
      effectiveRoute.codec = m_attachedRoute->codec;
    }
    const bool transitioningOntoRoute = !m_attachedRoute.has_value() || *m_attachedRoute != effectiveRoute;
    const bool changed = routeStreamsToBt(snap, nextTarget->key.profile, transitioningOntoRoute);
    m_attachedRoute = std::move(effectiveRoute);
    if (changed && m_ops.onTopologyChanged) {
      m_ops.onTopologyChanged();
    }
    return;
  }

  saveNonBtDefaults(snap);
  if (!btModules.empty()) {
    (void)detachAndRestore(snap, false);
    m_needSettleOnNextAttach = true;
  } else if (externalCodecChange) {
    m_needSettleOnNextAttach = true;
  }
  m_attachedRoute.reset();

  const std::uint64_t generation = m_transitionGeneration;
  m_pendingRouteKey = nextTarget->key;

  if (m_needSettleOnNextAttach) {
    m_needSettleOnNextAttach = false;
    scheduleAsyncStep(freebsd_bt_audio::kProfileSwitchSettleDelay, [this, generation] {
      attemptAttach(generation, 0);
    });
    return;
  }

  attemptAttach(generation, 0);
}

void FreebsdBluetoothAudioRouter::attemptAttach(std::uint64_t generation, int attempt) {
  if (generation != m_transitionGeneration || m_codecSwitchPending || !m_lastTargetSnapshot.has_value()) {
    return;
  }
  const TargetRoute target = *m_lastTargetSnapshot;

  const bool accessible = !m_ops.checkDeviceAccessible || m_ops.checkDeviceAccessible(target.key.dspDevice);
  if (!accessible) {
    if (attempt + 1 >= freebsd_bt_audio::kMaxDspPollAttempts) {
      kLog.warn(
          "Bluetooth OSS device {} did not become accessible after {} attempts", target.key.dspDevice, attempt + 1
      );
      m_pendingTransition = false;
      m_pendingRouteKey.reset();
      return;
    }
    scheduleAsyncStep(freebsd_bt_audio::kDspPollInterval, [this, generation, nextAttempt = attempt + 1] {
      attemptAttach(generation, nextAttempt);
    });
    return;
  }

  m_pendingTransition = false;
  m_pendingRouteKey.reset();

  if (!m_ops.queryPulse || !m_ops.runPactl) {
    return;
  }

  const freebsd_bt_audio::PulseSnapshot snap = m_ops.queryPulse();
  if (!snap.available) {
    return;
  }
  saveNonBtDefaults(snap);

  std::vector<const freebsd_bt_audio::PulseModuleInfo*> btModules;
  for (const auto& mod : snap.modules) {
    if (freebsd_bt_audio::isBsdBluezModule(mod)) {
      btModules.push_back(&mod);
    }
  }

  if (btModules.size() == 1U
      && freebsd_bt_audio::moduleMatchesTarget(*btModules[0], target.key.profile, target.key.dspDevice)) {
    const bool changed = routeStreamsToBt(snap, target.key.profile, true);
    m_attachedRoute = target.key;
    if (changed && m_ops.onTopologyChanged) {
      m_ops.onTopologyChanged();
    }
    return;
  }

  if (!btModules.empty()) {
    (void)detachAndRestore(snap, false);
  }

  const std::vector<std::string> loadArgs = freebsd_bt_audio::buildModuleOssLoadArgs(target.device);
  if (!m_ops.runPactl(loadArgs)) {
    kLog.warn("failed to load PulseAudio module-oss for {}", target.key.dspDevice);
    return;
  }

  freebsd_bt_audio::PulseSnapshot postSnap = m_ops.queryPulse();
  if (!postSnap.available) {
    postSnap = snap;
  }
  (void)routeStreamsToBt(postSnap, target.key.profile, true);
  m_attachedRoute = target.key;
  if (m_ops.onTopologyChanged) {
    m_ops.onTopologyChanged();
  }
}
