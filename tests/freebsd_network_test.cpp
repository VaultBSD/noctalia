#include "platform/freebsd/freebsd_network_factory.h"
#include "platform/freebsd/freebsd_network_service.h"
#include "tests/test_check.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {

  using freebsd_network::InterfaceProbeResult;
  using freebsd_network::InterfaceSnapshot;
  using freebsd_network::Ioctl80211Info;
  using freebsd_network::NetworkSnapshot;
  using freebsd_network::WpaSavedNetwork;
  using freebsd_network::WpaStatusInfo;
  using network_manager_security::KeyManagement;

  InterfaceSnapshot makeIface(
      const std::string& name, bool wireless, bool up, bool running, bool mediaActive, const std::string& ipv4 = {},
      const std::string& ssid = {}, std::uint32_t freq = 0U, int rssiDbm = -100, bool hasRssi = false,
      bool associating = false
  ) {
    InterfaceSnapshot snap;
    snap.name = name;
    snap.isWireless = wireless;
    snap.isUp = up;
    snap.isRunning = running;
    snap.mediaActive = mediaActive;
    snap.ipv4 = ipv4;
    snap.associatedSsid = ssid;
    snap.frequencyMhz = freq;
    snap.rssiDbm = rssiDbm;
    snap.hasRssi = hasRssi;
    snap.associating = associating;
    return snap;
  }

  AccessPointInfo makeAp(
      const std::string& path, const std::string& dev, const std::string& ssid, std::uint8_t strength, bool secured,
      KeyManagement km = KeyManagement::Psk
  ) {
    AccessPointInfo ap;
    ap.path = path;
    ap.devicePath = dev;
    ap.ssid = ssid;
    ap.strength = strength;
    ap.secured = secured;
    ap.keyManagement = km;
    return ap;
  }

  void testRssiDbmToPercent() {
    TEST_CHECK(freebsd_network::rssiDbmToPercent(-110) == 0);
    TEST_CHECK(freebsd_network::rssiDbmToPercent(-100) == 0);
    TEST_CHECK(freebsd_network::rssiDbmToPercent(-90) == 20);
    TEST_CHECK(freebsd_network::rssiDbmToPercent(-65) == 70);
    TEST_CHECK(freebsd_network::rssiDbmToPercent(-50) == 100);
    TEST_CHECK(freebsd_network::rssiDbmToPercent(-30) == 100);
  }

  void testParseWpaStatus() {
    constexpr std::string_view kSample = "bssid=EE:03:85:36:83:98\n"
                                         "freq=5200\n"
                                         "ssid=skynet\n"
                                         "id=0\n"
                                         "mode=station\n"
                                         "key_mgmt=WPA2-PSK\n"
                                         "wpa_state=COMPLETED\n"
                                         "ip_address=192.168.1.126\n";

    const WpaStatusInfo info = freebsd_network::parseWpaStatus(kSample);
    TEST_CHECK(info.wpaState == "completed");
    TEST_CHECK(info.ssid == "skynet");
    TEST_CHECK(info.bssid == "ee:03:85:36:83:98");
    TEST_CHECK(info.ipAddress == "192.168.1.126");
    TEST_CHECK(info.keyMgmt == "WPA2-PSK");
    TEST_CHECK(info.frequencyMhz == 5200U);

    TEST_CHECK(
        freebsd_network::decodeWpaSsid(R"(Cafe\x20\xe2\x98\x95\"\\_\t\n\r\e\z\)")
        == "Cafe \xe2\x98\x95\"\\_\t\n\r\x1b\\z\\"
    );
    const WpaStatusInfo spacedStatus = freebsd_network::parseWpaStatus("ssid=TrailSpace \r\nwpa_state=SCANNING\n");
    TEST_CHECK(spacedStatus.ssid == "TrailSpace ");
    TEST_CHECK(spacedStatus.wpaState == "scanning");
  }

  void testParseWpaScanResults() {
    constexpr std::string_view kScan = "bssid / frequency / signal level / flags / ssid\n"
                                       "ee:03:85:36:83:98\t5200\t-68\t[WPA2-PSK-CCMP][ESS]\tskynet\n"
                                       "aa:bb:cc:dd:ee:01\t2412\t-80\t[WPA2-PSK+SAE-CCMP][ESS]\tMeshHome\n"
                                       "aa:bb:cc:dd:ee:02\t5180\t-55\t[WPA2-EAP+FT/EAP-CCMP][ESS]\tCorpNet\n"
                                       "aa:bb:cc:dd:ee:03\t2437\t-90\t[ESS]\tCafeGuest \n"
                                       "aa:bb:cc:dd:ee:04\t2462\t-75\t[ESS]\t\n";

    const std::vector<AccessPointInfo> aps = freebsd_network::parseWpaScanResults(kScan);
    TEST_CHECK(aps.size() == 4U);

    TEST_CHECK(aps[0].ssid == "skynet");
    TEST_CHECK(aps[0].strength == 64U);
    TEST_CHECK(aps[0].secured);
    TEST_CHECK(aps[0].keyManagement == KeyManagement::Psk);

    TEST_CHECK(aps[1].ssid == "MeshHome");
    TEST_CHECK(aps[1].strength == 40U);
    TEST_CHECK(aps[1].secured);
    TEST_CHECK(aps[1].keyManagement == KeyManagement::Sae);

    TEST_CHECK(aps[2].ssid == "CorpNet");
    TEST_CHECK(aps[2].strength == 90U);
    TEST_CHECK(aps[2].secured);
    TEST_CHECK(aps[2].keyManagement == KeyManagement::Enterprise);

    TEST_CHECK(aps[3].ssid == "CafeGuest ");
    TEST_CHECK(aps[3].strength == 20U);
    TEST_CHECK(!aps[3].secured);
  }

  void testParseWpaListNetworks() {
    constexpr std::string_view kNets = "network id / ssid / bssid / flags\n"
                                       "0\tskynet\tany\t[CURRENT]\n"
                                       "1\tBackupNet\tany\t[DISABLED]\n"
                                       "2\t\tany\t\n";

    const std::vector<WpaSavedNetwork> nets = freebsd_network::parseWpaListNetworks(kNets);
    TEST_CHECK(nets.size() == 2U);
    TEST_CHECK(nets[0].id == 0);
    TEST_CHECK(nets[0].ssid == "skynet");
    TEST_CHECK(nets[0].current);
    TEST_CHECK(nets[1].id == 1);
    TEST_CHECK(nets[1].ssid == "BackupNet");
    TEST_CHECK(!nets[1].current);
  }

  void testParseRsnWpaIes() {
    // Open network: empty IEs, privacy bit false.
    {
      const auto [secured, km] = freebsd_network::parseRsnWpaIes({}, false);
      TEST_CHECK(!secured);
      TEST_CHECK(km == KeyManagement::Psk);
    }

    // Legacy WEP: empty IEs, privacy bit true.
    {
      const auto [secured, km] = freebsd_network::parseRsnWpaIes({}, true);
      TEST_CHECK(secured);
      TEST_CHECK(km == KeyManagement::Psk);
    }

    // RSN IE (48) with 1 pairwise cipher and 1 AKM (SAE = 00-0F-AC-08).
    {
      const std::array<std::uint8_t, 20> rsnSae = {
          48U,   18U,                 // Element ID + len
          0x01U, 0x00U,               // Version 1
          0x00U, 0x0FU, 0xACU, 0x04U, // Group cipher CCMP
          0x01U, 0x00U,               // Pairwise count = 1
          0x00U, 0x0FU, 0xACU, 0x04U, // Pairwise CCMP
          0x01U, 0x00U,               // AKM count = 1
          0x00U, 0x0FU, 0xACU, 0x08U, // AKM SAE (type 8)
      };
      const auto [secured, km] = freebsd_network::parseRsnWpaIes(rsnSae, true);
      TEST_CHECK(secured);
      TEST_CHECK(km == KeyManagement::Sae);
    }

    // RSN IE (48) with 802.1X EAP AKM (00-0F-AC-01).
    {
      const std::array<std::uint8_t, 20> rsnEap = {
          48U,   18U,                 // Element ID + len
          0x01U, 0x00U,               // Version 1
          0x00U, 0x0FU, 0xACU, 0x04U, // Group cipher CCMP
          0x01U, 0x00U,               // Pairwise count = 1
          0x00U, 0x0FU, 0xACU, 0x04U, // Pairwise CCMP
          0x01U, 0x00U,               // AKM count = 1
          0x00U, 0x0FU, 0xACU, 0x01U, // AKM 802.1X (type 1)
      };
      const auto [secured, km] = freebsd_network::parseRsnWpaIes(rsnEap, true);
      TEST_CHECK(secured);
      TEST_CHECK(km == KeyManagement::Enterprise);
    }

    // Vendor WPA1 IE (221) with OUI 00:50:F2:01 and PSK AKM.
    {
      const std::array<std::uint8_t, 16> wpa1 = {
          221U, 14U, 0x00U, 0x50U, 0xF2U, 0x01U, 0x01U, 0x00U, 0x00U, 0x50U, 0xF2U, 0x04U, 0x01U, 0x00U, 0x00U, 0x50U,
      };
      const auto [secured, km] = freebsd_network::parseRsnWpaIes(wpa1, true);
      TEST_CHECK(secured);
      TEST_CHECK(km == KeyManagement::Psk);
    }

    // Vendor WPA1 IE (221) with OUI 00:50:F2:01 and 802.1X Enterprise AKM (00:50:F2:01).
    {
      const std::array<std::uint8_t, 24> wpa1Ent = {
          221U,  22U,                 // Element ID + len
          0x00U, 0x50U, 0xF2U, 0x01U, // WPA OUI + type 1
          0x01U, 0x00U,               // Version 1
          0x00U, 0x50U, 0xF2U, 0x02U, // Multicast TKIP
          0x01U, 0x00U,               // Unicast count = 1
          0x00U, 0x50U, 0xF2U, 0x04U, // Unicast CCMP
          0x01U, 0x00U,               // AKM count = 1
          0x00U, 0x50U, 0xF2U, 0x01U, // AKM 802.1X
      };
      const auto [secured, km] = freebsd_network::parseRsnWpaIes(wpa1Ent, true);
      TEST_CHECK(secured);
      TEST_CHECK(km == KeyManagement::Enterprise);
    }
  }

  void testMergeAccessPoints() {
    const std::vector<AccessPointInfo> primary = {
        makeAp("bssid1", "wlan0", "skynet", 50U, true, KeyManagement::Psk),
        makeAp("bssid2", "wlan0", "Guest", 30U, false, KeyManagement::Psk),
    };
    const std::vector<AccessPointInfo> secondary = {
        makeAp("bssid1b", "wlan0", "skynet", 72U, true, KeyManagement::Sae),
        makeAp("bssid3", "wlan0", "Neighbor", 45U, true, KeyManagement::Psk),
    };

    const std::vector<AccessPointInfo> merged = freebsd_network::mergeAccessPoints(primary, secondary, "skynet");
    TEST_CHECK(merged.size() == 3U);
    TEST_CHECK(merged[0].ssid == "skynet");
    TEST_CHECK(merged[0].strength == 72U);
    TEST_CHECK(merged[0].active);
    TEST_CHECK(merged[0].keyManagement == KeyManagement::Sae);
    TEST_CHECK(!merged[1].active);
    TEST_CHECK(merged[2].ssid == "Neighbor");
    TEST_CHECK(!merged[2].active);
  }

  void testBuildNetworkState() {
    // Both wired (ue0) and wifi (wlan0) connected; default route decides primary connectivity.
    {
      NetworkSnapshot snap;
      snap.defaultRouteInterface = "wlan0";
      snap.interfaces = {
          makeIface("ue0", false, true, true, true, "10.20.0.166"),
          makeIface("wlan0", true, true, true, true, "192.168.1.126", "skynet", 5200U, -68, true),
      };

      const NetworkState state = freebsd_network::buildNetworkState(snap);
      TEST_CHECK(state.connected);
      TEST_CHECK(state.kind == NetworkConnectivity::Wireless);
      TEST_CHECK(state.interfaceName == "wlan0");
      TEST_CHECK(state.ipv4 == "192.168.1.126");
      TEST_CHECK(state.ssid == "skynet");
      TEST_CHECK(state.frequencyMhz == 5200U);
      TEST_CHECK(state.signalStrength == 64U);
      TEST_CHECK(state.wirelessEnabled);
    }

    // Same setup but wired interface owns the default route.
    {
      NetworkSnapshot snap;
      snap.defaultRouteInterface = "ue0";
      snap.interfaces = {
          makeIface("ue0", false, true, true, true, "10.20.0.166"),
          makeIface("wlan0", true, true, true, true, "192.168.1.126", "skynet", 5200U, -68, true),
      };

      const NetworkState state = freebsd_network::buildNetworkState(snap);
      TEST_CHECK(state.connected);
      TEST_CHECK(state.kind == NetworkConnectivity::Wired);
      TEST_CHECK(state.interfaceName == "ue0");
      TEST_CHECK(state.ipv4 == "10.20.0.166");
    }

    // Associating state sets resolving=true and connected=false.
    {
      NetworkSnapshot snap;
      snap.interfaces = {
          makeIface("wlan0", true, true, true, false, {}, "skynet", 0U, -100, false, true),
      };

      const NetworkState state = freebsd_network::buildNetworkState(snap);
      TEST_CHECK(!state.connected);
      TEST_CHECK(state.resolving);
      TEST_CHECK(state.kind == NetworkConnectivity::Wireless);
      TEST_CHECK(state.ssid == "skynet");
    }

    // Explicit wireless disabled override clears wirelessEnabled even if iface is UP.
    {
      NetworkSnapshot snap;
      snap.wirelessEnabledOverride = false;
      snap.interfaces = {
          makeIface("wlan0", true, true, false, false),
      };
      const NetworkState state = freebsd_network::buildNetworkState(snap);
      TEST_CHECK(!state.connected);
      TEST_CHECK(!state.wirelessEnabled);
    }
  }

  void testFreebsdNetworkServiceMockOps() {
    std::array<int, 2> pipeFds{-1, -1};
    TEST_CHECK(::pipe(pipeFds.data()) == 0);
    const int flags = ::fcntl(pipeFds[0], F_GETFL, 0);
    TEST_CHECK(flags >= 0);
    TEST_CHECK(::fcntl(pipeFds[0], F_SETFL, flags | O_NONBLOCK) == 0);

    std::vector<std::string> wpaCmds;
    std::vector<std::pair<std::string, bool>> ifaceUpCalls;
    bool ifconfigScanCalled = false;

    FreebsdNetworkOps ops{
        .probeInterfaces =
            [] {
              InterfaceProbeResult res;
              res.defaultRouteInterface = "wlan0";
              res.interfaces = {
                  makeIface("ue0", false, false, false, false),
                  makeIface("wlan0", true, true, true, true, "192.168.1.126"),
              };
              return res;
            },
        .probe80211State = [](const std::string&) -> std::optional<Ioctl80211Info> {
          return Ioctl80211Info{
              .ssid = "skynet",
              .bssid = "ee:03:85:36:83:98",
              .frequencyMhz = 5200U,
              .rssiDbm = -68,
              .hasRssi = true,
          };
        },
        .probe80211Scan = [](const std::string&) -> std::vector<AccessPointInfo> {
          return {
              makeAp("ee:03:85:36:83:98", "wlan0", "skynet", 64U, true, KeyManagement::Psk),
          };
        },
        .wpaControl = [&](const std::string&, const std::string& cmd) -> std::optional<std::string> {
          wpaCmds.push_back(cmd);
          if (cmd == "STATUS") {
            return std::string("wpa_state=COMPLETED\nssid=skynet\nip_address=192.168.1.126\n");
          }
          if (cmd == "SCAN_RESULTS") {
            return std::string(
                "bssid / frequency / signal level / flags / ssid\n"
                "ee:03:85:36:83:98\t5200\t-68\t[WPA2-PSK-CCMP][ESS]\tskynet\n"
            );
          }
          if (cmd == "LIST_NETWORKS") {
            return std::string(
                "network id / ssid / bssid / flags\n"
                "0\tskynet\tany\t[CURRENT]\n"
            );
          }
          if (cmd == "ADD_NETWORK") {
            return std::string("1\n");
          }
          return std::string("OK\n");
        },
        .triggerIfconfigScan =
            [&](const std::string&) {
              ifconfigScanCalled = true;
              return true;
            },
        .setInterfaceUp =
            [&](const std::string& ifname, bool up) {
              ifaceUpCalls.emplace_back(ifname, up);
              return true;
            },
        .openRouteSocket = [&] { return pipeFds[0]; },
    };

    FreebsdNetworkService service(ops);
    TEST_CHECK(service.available());
    TEST_CHECK(service.hasStateSnapshot());
    TEST_CHECK(service.canActivateWiredConnection());
    TEST_CHECK(service.watchFd() == pipeFds[0]);
    TEST_CHECK(service.state().connected);
    TEST_CHECK(service.state().kind == NetworkConnectivity::Wireless);
    TEST_CHECK(service.state().ssid == "skynet");
    TEST_CHECK(service.state().frequencyMhz == 5200U);
    TEST_CHECK(service.state().signalStrength == 64U);
    TEST_CHECK(service.hasSavedConnection("skynet"));
    TEST_CHECK(!service.hasSavedConnection("OtherNet"));
    TEST_CHECK(!service.accessPoints().empty());
    TEST_CHECK(service.accessPoints()[0].active);

    // Watch fd drain check.
    const char wakeByte = 'r';
    TEST_CHECK(::write(pipeFds[1], &wakeByte, 1) == 1);
    service.dispatchWatch();
    char drainCheck = 0;
    TEST_CHECK(::read(pipeFds[0], &drainCheck, 1) == -1 && errno == EAGAIN);
    ::close(pipeFds[1]);

    // requestScan uses wpaControl SCAN without needing ifconfig fallback.
    wpaCmds.clear();
    service.requestScan();
    TEST_CHECK(service.state().scanning);
    TEST_CHECK(!ifconfigScanCalled);
    TEST_CHECK(std::ranges::find(wpaCmds, "SCAN") != wpaCmds.end());

    // activateAccessPoint uses SELECT_NETWORK for saved network.
    wpaCmds.clear();
    TEST_CHECK(service.activateAccessPoint(service.accessPoints()[0]));
    TEST_CHECK(std::ranges::find(wpaCmds, "SELECT_NETWORK 0") != wpaCmds.end());

    // activateAccessPoint with new PSK provisions a network via ADD_NETWORK/SET_NETWORK,
    // preserves quotes/backslashes unescaped, enables all networks before SAVE_CONFIG,
    // accepts 64-hex raw PSK unquoted, rejects too-short PSKs and Enterprise APs,
    // and connects unsaved OWE networks cleanly.
    wpaCmds.clear();
    const AccessPointInfo newAp = makeAp("aa:bb:cc:dd:ee:01", "wlan0", "NewNet", 80U, true, KeyManagement::Sae);
    TEST_CHECK(service.activateAccessPoint(newAp, R"(pass"word\1)"));
    TEST_CHECK(std::ranges::find(wpaCmds, "ADD_NETWORK") != wpaCmds.end());
    TEST_CHECK(std::ranges::find(wpaCmds, "SET_NETWORK 1 key_mgmt SAE") != wpaCmds.end());
    TEST_CHECK(std::ranges::find(wpaCmds, R"(SET_NETWORK 1 psk "pass"word\1")") != wpaCmds.end());
    TEST_CHECK(std::ranges::find(wpaCmds, "ENABLE_NETWORK 1") != wpaCmds.end());
    const auto enableAllIt = std::ranges::find(wpaCmds, "ENABLE_NETWORK all");
    const auto saveCfgIt = std::ranges::find(wpaCmds, "SAVE_CONFIG");
    TEST_CHECK(enableAllIt != wpaCmds.end() && saveCfgIt != wpaCmds.end() && enableAllIt < saveCfgIt);

    wpaCmds.clear();
    const AccessPointInfo pskAp = makeAp("aa:bb:cc:dd:ee:02", "wlan0", "HexNet", 75U, true, KeyManagement::Psk);
    const std::string rawHexPsk(64, 'a');
    TEST_CHECK(service.activateAccessPoint(pskAp, rawHexPsk));
    TEST_CHECK(std::ranges::find(wpaCmds, "SET_NETWORK 1 psk " + rawHexPsk) != wpaCmds.end());
    TEST_CHECK(!service.activateAccessPoint(pskAp, "short"));

    const AccessPointInfo entAp = makeAp("aa:bb:cc:dd:ee:03", "wlan0", "CorpNet", 70U, true, KeyManagement::Enterprise);
    TEST_CHECK(!service.activateAccessPoint(entAp, "supersecret"));

    wpaCmds.clear();
    const AccessPointInfo oweAp = makeAp("aa:bb:cc:dd:ee:04", "wlan0", "OpenOwe", 65U, true, KeyManagement::Owe);
    TEST_CHECK(service.activateAccessPoint(oweAp));
    TEST_CHECK(std::ranges::find(wpaCmds, "SET_NETWORK 1 key_mgmt OWE") != wpaCmds.end());

    // setWirelessEnabled disables then enables and invokes completion callback.
    wpaCmds.clear();
    std::optional<bool> completed;
    service.setWirelessEnabled(false, [&](bool ok) { completed = ok; });
    TEST_CHECK(completed.has_value() && *completed);
    TEST_CHECK(!service.state().wirelessEnabled);
    TEST_CHECK(std::ranges::find(wpaCmds, "DISCONNECT") != wpaCmds.end());
    TEST_CHECK(std::ranges::find(wpaCmds, "DISABLE_NETWORK all") != wpaCmds.end());

    wpaCmds.clear();
    completed.reset();
    service.setWirelessEnabled(true, [&](bool ok) { completed = ok; });
    TEST_CHECK(completed.has_value() && *completed);
    TEST_CHECK(service.state().wirelessEnabled);
    TEST_CHECK(std::ranges::find(wpaCmds, "ENABLE_NETWORK all") != wpaCmds.end());
    TEST_CHECK(std::ranges::find(wpaCmds, "RECONNECT") != wpaCmds.end());

    // disconnect & forgetSsid & activateWiredConnection.
    wpaCmds.clear();
    service.disconnect();
    TEST_CHECK(std::ranges::find(wpaCmds, "DISCONNECT") != wpaCmds.end());

    wpaCmds.clear();
    service.forgetSsid("skynet");
    TEST_CHECK(std::ranges::find(wpaCmds, "REMOVE_NETWORK 0") != wpaCmds.end());

    TEST_CHECK(service.activateWiredConnection());
    TEST_CHECK(!ifaceUpCalls.empty());
    TEST_CHECK(ifaceUpCalls.back().first == "ue0");
    TEST_CHECK(ifaceUpCalls.back().second);
  }

  class TempRcDir {
  public:
    TempRcDir() {
      m_dir = std::filesystem::temp_directory_path() / ("noctalia-freebsd-rc-test-" + std::to_string(::getpid()));
      std::error_code ec;
      std::filesystem::remove_all(m_dir, ec);
      std::filesystem::create_directories(m_dir);
    }

    ~TempRcDir() {
      std::error_code ec;
      std::filesystem::remove_all(m_dir, ec);
    }

    TempRcDir(const TempRcDir&) = delete;
    TempRcDir& operator=(const TempRcDir&) = delete;

    const std::filesystem::path& dir() const noexcept { return m_dir; }

  private:
    std::filesystem::path m_dir;
  };

  void writeRcFile(const std::filesystem::path& path, std::string_view content) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::out | std::ios::trunc | std::ios::binary);
    TEST_CHECK(out.is_open());
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    TEST_CHECK(out.good());
  }

  void testParseRcConfServiceEnabled() {
    using freebsd_network_factory::parseRcConfServiceEnabled;

    // Truthy values: double quotes, single quotes, unquoted, case-insensitive.
    TEST_CHECK(parseRcConfServiceEnabled("bsdnmd_enable=\"YES\"\n", "bsdnmd_enable") == std::optional<bool>(true));
    TEST_CHECK(parseRcConfServiceEnabled("bsdnmd_enable='yes'\n", "bsdnmd_enable") == std::optional<bool>(true));
    TEST_CHECK(parseRcConfServiceEnabled("bsdnmd_enable=true\n", "bsdnmd_enable") == std::optional<bool>(true));
    TEST_CHECK(parseRcConfServiceEnabled("bsdnmd_enable=on\n", "bsdnmd_enable") == std::optional<bool>(true));
    TEST_CHECK(parseRcConfServiceEnabled("bsdnmd_enable=1\n", "bsdnmd_enable") == std::optional<bool>(true));
    TEST_CHECK(parseRcConfServiceEnabled("bsdnmd_enable=\"TrUe\"\n", "bsdnmd_enable") == std::optional<bool>(true));

    // Falsy values.
    TEST_CHECK(parseRcConfServiceEnabled("bsdnmd_enable=\"NO\"\n", "bsdnmd_enable") == std::optional<bool>(false));
    TEST_CHECK(parseRcConfServiceEnabled("bsdnmd_enable='false'\n", "bsdnmd_enable") == std::optional<bool>(false));
    TEST_CHECK(parseRcConfServiceEnabled("bsdnmd_enable=off\n", "bsdnmd_enable") == std::optional<bool>(false));
    TEST_CHECK(parseRcConfServiceEnabled("bsdnmd_enable=0\n", "bsdnmd_enable") == std::optional<bool>(false));

    // Inline comments and leading whitespace / CRLF.
    TEST_CHECK(
        parseRcConfServiceEnabled("  \tbsdnmd_enable=\"YES\" # enable bsdnmd\r\n", "bsdnmd_enable")
        == std::optional<bool>(true)
    );
    TEST_CHECK(
        parseRcConfServiceEnabled("bsdnmd_enable='NO'#disabled\n", "bsdnmd_enable") == std::optional<bool>(false)
    );

    // Commented-out lines ignored.
    TEST_CHECK(!parseRcConfServiceEnabled("# bsdnmd_enable=\"YES\"\n", "bsdnmd_enable").has_value());
    TEST_CHECK(!parseRcConfServiceEnabled("  #bsdnmd_enable=\"YES\"\n", "bsdnmd_enable").has_value());

    // Last valid assignment wins.
    TEST_CHECK(
        parseRcConfServiceEnabled("bsdnmd_enable=\"YES\"\nbsdnmd_enable=\"NO\"\n", "bsdnmd_enable")
        == std::optional<bool>(false)
    );
    TEST_CHECK(
        parseRcConfServiceEnabled("bsdnmd_enable=\"NO\"\nbsdnmd_enable=\"YES\"\n", "bsdnmd_enable")
        == std::optional<bool>(true)
    );

    // Unrelated prefix/suffix variables ignored.
    TEST_CHECK(!parseRcConfServiceEnabled("my_bsdnmd_enable=\"YES\"\nbsdnmd_enable_extra=\"YES\"\n", "bsdnmd_enable")
                    .has_value());

    // Invalid values ignored cleanly and do not overwrite a prior valid assignment.
    TEST_CHECK(!parseRcConfServiceEnabled("bsdnmd_enable=\"maybe\"\n", "bsdnmd_enable").has_value());
    TEST_CHECK(
        parseRcConfServiceEnabled("bsdnmd_enable=\"YES\"\nbsdnmd_enable=\"maybe\"\n", "bsdnmd_enable")
        == std::optional<bool>(true)
    );
    TEST_CHECK(
        parseRcConfServiceEnabled("bsdnmd_enable=\"NO\"\nbsdnmd_enable=\"bogus\"\n", "bsdnmd_enable")
        == std::optional<bool>(false)
    );
  }

  void testIsBsdnmdRcEnabled() {
    using freebsd_network_factory::isBsdnmdRcEnabled;

    TempRcDir temp;
    const auto rcConf = temp.dir() / "etc/rc.conf";
    const auto rcConfLocal = temp.dir() / "etc/rc.conf.local";
    const auto rcConfD = temp.dir() / "etc/rc.conf.d/bsdnmd";
    const auto localRcConfD = temp.dir() / "usr/local/etc/rc.conf.d/bsdnmd";

    // Missing files return false.
    TEST_CHECK(!isBsdnmdRcEnabled({rcConf, rcConfLocal, rcConfD, localRcConfD}));

    // Directories are non-regular and ignored cleanly.
    std::filesystem::create_directories(temp.dir() / "subdir");
    TEST_CHECK(!isBsdnmdRcEnabled({temp.dir() / "subdir"}));

    // Precedence override across multiple rc files.
    writeRcFile(rcConf, "hostname=\"bsdbox\"\nbsdnmd_enable=\"YES\"\n");
    TEST_CHECK(isBsdnmdRcEnabled({rcConf, rcConfLocal, rcConfD, localRcConfD}));

    writeRcFile(rcConfLocal, "bsdnmd_enable=\"NO\"\n");
    TEST_CHECK(!isBsdnmdRcEnabled({rcConf, rcConfLocal, rcConfD, localRcConfD}));

    writeRcFile(rcConfD, "bsdnmd_enable=\"YES\"\n");
    TEST_CHECK(isBsdnmdRcEnabled({rcConf, rcConfLocal, rcConfD, localRcConfD}));

    // File without bsdnmd_enable preserves prior decision.
    writeRcFile(localRcConfD, "# unrelated comment\nbsdnmd_flags=\"-v\"\n");
    TEST_CHECK(isBsdnmdRcEnabled({rcConf, rcConfLocal, rcConfD, localRcConfD}));
  }

  void testSelectBackend() {
    using freebsd_network_factory::BackendChoice;
    using freebsd_network_factory::selectBackend;

    // Without system bus, always Native regardless of flags.
    TEST_CHECK(selectBackend(false, false, false, false) == BackendChoice::Native);
    TEST_CHECK(selectBackend(false, true, false, false) == BackendChoice::Native);
    TEST_CHECK(selectBackend(false, false, true, false) == BackendChoice::Native);
    TEST_CHECK(selectBackend(false, false, false, true) == BackendChoice::Native);
    TEST_CHECK(selectBackend(false, true, true, true) == BackendChoice::Native);

    // nmOwned beats wpaOwned and Native.
    TEST_CHECK(selectBackend(true, true, false, false) == BackendChoice::NetworkManager);
    TEST_CHECK(selectBackend(true, true, false, true) == BackendChoice::NetworkManager);

    // bsdnmdEnabled beats wpaOwned and Native.
    TEST_CHECK(selectBackend(true, false, true, false) == BackendChoice::NetworkManager);
    TEST_CHECK(selectBackend(true, false, true, true) == BackendChoice::NetworkManager);
    TEST_CHECK(selectBackend(true, true, true, true) == BackendChoice::NetworkManager);

    // wpaOwned beats Native when neither nmOwned nor bsdnmdEnabled.
    TEST_CHECK(selectBackend(true, false, false, true) == BackendChoice::WpaSupplicant);

    // Neither NM nor wpa_supplicant -> Native.
    TEST_CHECK(selectBackend(true, false, false, false) == BackendChoice::Native);
  }

} // namespace

int main() {
  testRssiDbmToPercent();
  testParseWpaStatus();
  testParseWpaScanResults();
  testParseWpaListNetworks();
  testParseRsnWpaIes();
  testMergeAccessPoints();
  testBuildNetworkState();
  testFreebsdNetworkServiceMockOps();
  testParseRcConfServiceEnabled();
  testIsBsdnmdRcEnabled();
  testSelectBackend();
  return 0;
}
