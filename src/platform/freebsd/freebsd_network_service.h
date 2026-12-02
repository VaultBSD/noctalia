#pragma once

#include "core/timer_manager.h"
#include "dbus/network/inetwork_service.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace freebsd_network {

  struct InterfaceSnapshot {
    std::string name;
    bool isWireless = false;
    bool isUp = false;
    bool isRunning = false;
    bool mediaActive = false;
    std::string ipv4;
    std::string associatedSsid;
    std::uint32_t frequencyMhz = 0;
    int rssiDbm = -100;
    bool hasRssi = false;
    bool associating = false;
  };

  struct WpaStatusInfo {
    std::string wpaState;
    std::string ssid;
    std::string bssid;
    std::string ipAddress;
    std::string keyMgmt;
    std::uint32_t frequencyMhz = 0;
  };

  struct WpaSavedNetwork {
    int id = -1;
    std::string ifname;
    std::string ssid;
    bool current = false;
  };

  struct Ioctl80211Info {
    std::string ssid;
    std::string bssid;
    std::uint32_t frequencyMhz = 0;
    int rssiDbm = -100;
    bool hasRssi = false;
  };

  struct InterfaceProbeResult {
    std::string defaultRouteInterface;
    std::vector<InterfaceSnapshot> interfaces;
  };

  struct NetworkSnapshot {
    std::string defaultRouteInterface;
    std::vector<InterfaceSnapshot> interfaces;
    std::vector<AccessPointInfo> accessPoints;
    std::vector<WpaSavedNetwork> savedNetworks;
    std::optional<bool> wirelessEnabledOverride;
    bool scanning = false;
  };

  [[nodiscard]] std::uint8_t rssiDbmToPercent(int dbm) noexcept;
  [[nodiscard]] WpaStatusInfo parseWpaStatus(std::string_view text);
  [[nodiscard]] std::string decodeWpaSsid(std::string_view escaped);
  [[nodiscard]] std::vector<AccessPointInfo> parseWpaScanResults(std::string_view text);
  [[nodiscard]] std::vector<WpaSavedNetwork> parseWpaListNetworks(std::string_view text);
  [[nodiscard]] std::pair<bool, network_manager_security::KeyManagement>
  parseRsnWpaIes(std::span<const std::uint8_t> ies, bool privacyBit);
  [[nodiscard]] std::vector<AccessPointInfo> mergeAccessPoints(
      const std::vector<AccessPointInfo>& primary, const std::vector<AccessPointInfo>& secondary,
      std::string_view activeSsid
  );
  [[nodiscard]] NetworkState buildNetworkState(const NetworkSnapshot& snapshot);

} // namespace freebsd_network

struct FreebsdNetworkOps {
  std::function<freebsd_network::InterfaceProbeResult()> probeInterfaces;
  std::function<std::optional<freebsd_network::Ioctl80211Info>(const std::string& ifname)> probe80211State;
  std::function<std::vector<AccessPointInfo>(const std::string& ifname)> probe80211Scan;
  std::function<std::optional<std::string>(const std::string& ifname, const std::string& cmd)> wpaControl;
  std::function<bool(const std::string& ifname)> triggerIfconfigScan;
  std::function<bool(const std::string& ifname, bool up)> setInterfaceUp;
  std::function<int()> openRouteSocket;
};

/// Native FreeBSD network backend backed by ifconfig/getifaddrs, SIOCGIFMEDIA,
/// PF_ROUTE notifications, lib80211 net80211 ioctls, and wpa_supplicant sockets.
class FreebsdNetworkService final : public INetworkService {
public:
  explicit FreebsdNetworkService(FreebsdNetworkOps ops = defaultOps());
  ~FreebsdNetworkService() override;

  FreebsdNetworkService(const FreebsdNetworkService&) = delete;
  FreebsdNetworkService& operator=(const FreebsdNetworkService&) = delete;
  FreebsdNetworkService(FreebsdNetworkService&&) = delete;
  FreebsdNetworkService& operator=(FreebsdNetworkService&&) = delete;

  void setChangeCallback(ChangeCallback callback) override;
  void refresh() override;

  bool available() const noexcept override { return m_available; }
  const NetworkState& state() const noexcept override { return m_state; }
  bool hasStateSnapshot() const noexcept override { return m_hasStateSnapshot; }
  const std::vector<AccessPointInfo>& accessPoints() const noexcept override { return m_accessPoints; }
  const std::vector<VpnConnectionInfo>& vpnConnections() const noexcept override { return m_vpnConnections; }

  void requestScan() override;
  bool activateAccessPoint(const AccessPointInfo& ap) override;
  bool activateAccessPoint(const AccessPointInfo& ap, const std::string& psk) override;
  bool activateVpnConnection(const VpnConnectionInfo& /*vpn*/) override { return false; }
  bool deactivateVpnConnection(const VpnConnectionInfo& /*vpn*/) override { return false; }
  bool canActivateWiredConnection() const noexcept override { return m_canActivateWired; }
  bool activateWiredConnection() override;
  void setWirelessEnabled(bool enabled, WirelessEnabledCompletion onComplete = {}) override;
  void disconnect() override;
  void forgetSsid(const std::string& ssid) override;
  bool hasSavedConnection(const std::string& ssid) const override;
  int watchFd() const noexcept override { return m_routeFd; }
  void dispatchWatch() override;

  static FreebsdNetworkOps defaultOps();

private:
  void rebuildState(NetworkChangeOrigin origin, bool forceNotify = false);
  [[nodiscard]] std::string primaryWirelessInterface() const;
  [[nodiscard]] std::string primaryWiredInterface() const;
  [[nodiscard]] bool sendControlOk(const std::string& ifname, const std::string& cmd) const;
  void saveConfigBestEffort(const std::string& ifname) const;
  void schedulePostActionRefresh(std::chrono::milliseconds delay);

  FreebsdNetworkOps m_ops;
  int m_routeFd = -1;
  bool m_available = false;
  bool m_canActivateWired = false;
  bool m_hasStateSnapshot = false;
  bool m_scanning = false;
  std::optional<bool> m_wirelessEnabledOverride;
  NetworkState m_state;
  std::vector<freebsd_network::InterfaceSnapshot> m_interfaces;
  std::vector<AccessPointInfo> m_accessPoints;
  std::vector<freebsd_network::WpaSavedNetwork> m_savedNetworks;
  const std::vector<VpnConnectionInfo> m_vpnConnections;
  ChangeCallback m_changeCallback;
  Timer m_routeDebounceTimer;
  Timer m_scanSettleTimer;
};
