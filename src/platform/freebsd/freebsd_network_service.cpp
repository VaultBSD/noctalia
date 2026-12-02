#include "platform/freebsd/freebsd_network_service.h"

#include "core/log.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <format>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <unordered_map>

#ifdef __FreeBSD__
#include <arpa/inet.h>
#include <ifaddrs.h>
extern "C" {
#include <lib80211/lib80211_ioctl.h>
}
#include <net/if.h>
#include <net/if_dl.h>
#include <net/if_media.h>
#include <net/if_types.h>
#include <net/route.h>
#include <net80211/ieee80211.h>
#include <net80211/ieee80211_ioctl.h>
#include <sys/ioctl.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#endif

namespace {

  constexpr Logger kLog("network.freebsd");
  constexpr std::chrono::milliseconds kRouteDebounceDelay{120};
  constexpr std::chrono::milliseconds kPostScanRefreshDelay{2800};
  constexpr std::chrono::milliseconds kPostConnectRefreshDelay{1500};

  [[nodiscard]] std::string trimView(std::string_view sv) {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n')) {
      sv.remove_prefix(1);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n')) {
      sv.remove_suffix(1);
    }
    return std::string(sv);
  }

  [[nodiscard]] std::string toLowerCopy(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (const char rawCh : sv) {
      const auto ch = static_cast<unsigned char>(rawCh);
      out.push_back(static_cast<char>(std::tolower(ch)));
    }
    return out;
  }

  [[nodiscard]] std::string hexEncodeBytes(std::string_view input) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(input.size() * 2);
    for (const char rawByte : input) {
      const auto byte = static_cast<unsigned char>(rawByte);
      out.push_back(kHex[(byte >> 4U) & 0x0FU]);
      out.push_back(kHex[byte & 0x0FU]);
    }
    return out;
  }

  [[nodiscard]] std::optional<std::string> formatQuotedWpaValue(std::string_view value) {
    if (value.empty()) {
      return std::nullopt;
    }
    std::string out = "\"";
    out.reserve(value.size() + 2);
    for (const char rawCh : value) {
      const auto ch = static_cast<unsigned char>(rawCh);
      if (ch < 0x20U || ch == 0x7FU) {
        return std::nullopt;
      }
      out.push_back(rawCh);
    }
    out.push_back('"');
    return out;
  }

  [[nodiscard]] std::optional<std::string> formatPskWpaValue(std::string_view psk) {
    if (psk.size() == 64U
        && std::ranges::all_of(psk, [](char ch) { return std::isxdigit(static_cast<unsigned char>(ch)) != 0; })) {
      return std::string(psk);
    }
    if (psk.size() < 8U || psk.size() > 63U) {
      return std::nullopt;
    }
    return formatQuotedWpaValue(psk);
  }

  [[nodiscard]] int hexDigitValue(char ch) noexcept {
    if (ch >= '0' && ch <= '9') {
      return ch - '0';
    }
    if (ch >= 'a' && ch <= 'f') {
      return 10 + (ch - 'a');
    }
    if (ch >= 'A' && ch <= 'F') {
      return 10 + (ch - 'A');
    }
    return -1;
  }

  [[nodiscard]] std::uint8_t signalStrengthForSnapshot(const freebsd_network::InterfaceSnapshot& iface) noexcept {
    return iface.hasRssi ? freebsd_network::rssiDbmToPercent(iface.rssiDbm) : 0U;
  }

  [[nodiscard]] std::pair<bool, network_manager_security::KeyManagement>
  securityFromWpaFlags(std::string_view flagsUpper) noexcept {
    using KM = network_manager_security::KeyManagement;
    const bool hasWpa = flagsUpper.contains("WPA") || flagsUpper.contains("RSN");
    const bool hasWep = flagsUpper.contains("WEP");
    const bool hasEap = flagsUpper.contains("EAP");
    const bool hasSae = flagsUpper.contains("SAE");
    const bool hasOwe = flagsUpper.contains("OWE");

    if (hasEap) {
      const bool suiteB = flagsUpper.contains("SUITE_B_192") || flagsUpper.contains("SUITE-B-192");
      return {true, suiteB ? KM::EnterpriseSuiteB : KM::Enterprise};
    }
    if (hasSae) {
      return {true, KM::Sae};
    }
    if (hasOwe) {
      return {true, KM::Owe};
    }
    if (hasWpa || hasWep) {
      return {true, KM::Psk};
    }
    return {false, KM::Psk};
  }

  void classifyRsnAkms(std::span<const std::uint8_t> akmData, std::uint32_t& rsnFlags) noexcept {
    for (std::size_t off = 0; off + 4 <= akmData.size(); off += 4) {
      const bool standardOUI = akmData[off] == 0x00U && akmData[off + 1] == 0x0FU && akmData[off + 2] == 0xACU;
      if (!standardOUI) {
        continue;
      }
      switch (akmData[off + 3]) {
      case 1U:
      case 3U:
      case 5U:
        rsnFlags |= network_manager_security::kNm80211ApSecKeyMgmt8021X;
        break;
      case 2U:
      case 4U:
      case 6U:
        rsnFlags |= network_manager_security::kNm80211ApSecKeyMgmtPsk;
        break;
      case 8U:
      case 9U:
        rsnFlags |= network_manager_security::kNm80211ApSecKeyMgmtSae;
        break;
      case 12U:
        rsnFlags |= network_manager_security::kNm80211ApSecKeyMgmtEapSuiteB192;
        break;
      case 18U:
        rsnFlags |= network_manager_security::kNm80211ApSecKeyMgmtOwe;
        break;
      default:
        break;
      }
    }
  }

  [[nodiscard]] std::uint32_t parseUnsignedPrefix(std::string_view sv) noexcept {
    std::uint32_t val = 0;
    const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), val);
    return (ec == std::errc{} && ptr == sv.data() + sv.size()) ? val : 0U;
  }

  [[nodiscard]] int parseSignedPrefix(std::string_view sv, int fallback = -100) noexcept {
    int val = fallback;
    const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), val);
    return (ec == std::errc{} && ptr == sv.data() + sv.size()) ? val : fallback;
  }

#ifdef __FreeBSD__
  constexpr std::string_view kWpaCtrlDir = "/var/run/wpa_supplicant";

  struct ScopedFd {
    int fd = -1;
    ScopedFd() = default;
    explicit ScopedFd(int rawFd) noexcept : fd(rawFd) {}
    ~ScopedFd() {
      if (fd >= 0) {
        ::close(fd);
      }
    }
    ScopedFd(const ScopedFd&) = delete;
    ScopedFd& operator=(const ScopedFd&) = delete;
  };

  struct ScopedUnlink {
    std::string path;
    std::string dir;
    ScopedUnlink() = default;
    ~ScopedUnlink() {
      if (!path.empty()) {
        ::unlink(path.c_str());
      }
      if (!dir.empty()) {
        ::rmdir(dir.c_str());
      }
    }
    ScopedUnlink(const ScopedUnlink&) = delete;
    ScopedUnlink& operator=(const ScopedUnlink&) = delete;
  };

  struct ScopedIfAddrs {
    struct ifaddrs* list = nullptr;
    ScopedIfAddrs() = default;
    ~ScopedIfAddrs() {
      if (list != nullptr) {
        ::freeifaddrs(list);
      }
    }
    ScopedIfAddrs(const ScopedIfAddrs&) = delete;
    ScopedIfAddrs& operator=(const ScopedIfAddrs&) = delete;
  };

  [[nodiscard]] bool isVirtualNonPhysicalIfName(std::string_view name) noexcept {
    return name.starts_with("lo")
        || name.starts_with("bridge")
        || name.starts_with("epair")
        || name.starts_with("tap")
        || name.starts_with("vmnet")
        || name.starts_with("pflog")
        || name.starts_with("pfsync")
        || name.starts_with("enc")
        || name.starts_with("tun")
        || name.starts_with("wg")
        || name.starts_with("gif")
        || name.starts_with("gre")
        || name.starts_with("stf");
  }

  [[nodiscard]] bool isZeroNetmaskSockaddr(const struct sockaddr* sa) noexcept {
    if (sa->sa_len == 0U) {
      return true;
    }
    if (sa->sa_family != AF_INET && sa->sa_family != AF_UNSPEC) {
      return false;
    }
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(sa);
    const std::size_t addrOff = offsetof(struct sockaddr_in, sin_addr);
    const std::size_t addrEnd = std::min<std::size_t>(sa->sa_len, sizeof(struct sockaddr_in));
    for (std::size_t idx = addrOff; idx < addrEnd; ++idx) {
      if (bytes[idx] != 0U) {
        return false;
      }
    }
    return true;
  }

  [[nodiscard]] std::string queryDefaultRouteInterface() {
    std::array<int, 6> mib = {CTL_NET, PF_ROUTE, 0, AF_INET, NET_RT_DUMP, 0};
    std::size_t len = 0;
    if (::sysctl(mib.data(), static_cast<unsigned int>(mib.size()), nullptr, &len, nullptr, 0) != 0 || len == 0) {
      return {};
    }
    std::vector<std::uint8_t> buf(len + 1024U);
    len = buf.size();
    if (::sysctl(mib.data(), static_cast<unsigned int>(mib.size()), buf.data(), &len, nullptr, 0) != 0) {
      return {};
    }

    std::size_t off = 0;
    while (off + sizeof(struct rt_msghdr) <= len) {
      const auto* rtm = reinterpret_cast<const struct rt_msghdr*>(buf.data() + off);
      if (rtm->rtm_msglen < sizeof(struct rt_msghdr) || off + rtm->rtm_msglen > len) {
        break;
      }
      if ((rtm->rtm_flags & (RTF_BLACKHOLE | RTF_REJECT)) == 0
          && (rtm->rtm_addrs & RTA_DST) != 0
          && rtm->rtm_index != 0U) {
        const std::uint8_t* ptr = buf.data() + off + sizeof(struct rt_msghdr);
        const std::uint8_t* msgEnd = buf.data() + off + rtm->rtm_msglen;
        bool isDefaultDst = false;
        bool hasNonZeroMask = false;

        for (int idx = 0; idx < RTAX_MAX; ++idx) {
          if ((rtm->rtm_addrs & (1 << idx)) == 0) {
            continue;
          }
          if (ptr + offsetof(struct sockaddr, sa_data) > msgEnd) {
            isDefaultDst = false;
            break;
          }
          const auto* sa = reinterpret_cast<const struct sockaddr*>(ptr);
          const std::size_t step = SA_SIZE(sa);
          if (ptr + step > msgEnd) {
            isDefaultDst = false;
            break;
          }
          if (idx == RTAX_DST) {
            if (sa->sa_family == AF_INET && sa->sa_len >= sizeof(struct sockaddr_in)) {
              const auto* sin = reinterpret_cast<const struct sockaddr_in*>(sa);
              isDefaultDst = (sin->sin_addr.s_addr == 0U);
            }
          } else if (idx == RTAX_NETMASK) {
            if (!isZeroNetmaskSockaddr(sa)) {
              hasNonZeroMask = true;
            }
          }
          ptr += step;
        }

        if (isDefaultDst && !hasNonZeroMask) {
          char nameBuf[IF_NAMESIZE]{};
          if (::if_indextoname(rtm->rtm_index, nameBuf) != nullptr) {
            return std::string(nameBuf);
          }
        }
      }
      off += rtm->rtm_msglen;
    }
    return {};
  }

  freebsd_network::InterfaceProbeResult freebsdProbeInterfaces() {
    freebsd_network::InterfaceProbeResult res;
    res.defaultRouteInterface = queryDefaultRouteInterface();

    ScopedIfAddrs ifaGuard;
    if (::getifaddrs(&ifaGuard.list) != 0 || ifaGuard.list == nullptr) {
      return res;
    }

    const ScopedFd sockGuard{::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0)};
    std::unordered_map<std::string, freebsd_network::InterfaceSnapshot> byName;
    std::unordered_map<std::string, bool> isEthernetLinkByName;
    std::vector<std::string> order;

    for (struct ifaddrs* ifa = ifaGuard.list; ifa != nullptr; ifa = ifa->ifa_next) {
      if (ifa->ifa_name == nullptr) {
        continue;
      }
      const std::string name(ifa->ifa_name);
      if (isVirtualNonPhysicalIfName(name) || (ifa->ifa_flags & (IFF_LOOPBACK | IFF_POINTOPOINT)) != 0U) {
        continue;
      }

      if (ifa->ifa_addr != nullptr && ifa->ifa_addr->sa_family == AF_LINK) {
        const auto* sdl = reinterpret_cast<const struct sockaddr_dl*>(ifa->ifa_addr);
        if (sdl->sdl_type == IFT_ETHER) {
          isEthernetLinkByName[name] = true;
        }
      }

      auto it = byName.find(name);
      if (it == byName.end()) {
        freebsd_network::InterfaceSnapshot snap;
        snap.name = name;
        snap.isUp = (ifa->ifa_flags & IFF_UP) != 0U;
        snap.isRunning = (ifa->ifa_flags & IFF_RUNNING) != 0U;
        snap.isWireless = name.starts_with("wlan");
        snap.mediaActive = snap.isUp && snap.isRunning;

        if (sockGuard.fd >= 0) {
          struct ifmediareq ifmr{};
          std::strncpy(ifmr.ifm_name, name.c_str(), sizeof(ifmr.ifm_name) - 1U);
          if (::ioctl(sockGuard.fd, SIOCGIFMEDIA, &ifmr) == 0) {
            const int mediaType = IFM_TYPE(ifmr.ifm_current);
            if (mediaType == IFM_IEEE80211) {
              snap.isWireless = true;
            }
            if ((ifmr.ifm_status & IFM_AVALID) != 0) {
              snap.mediaActive = (ifmr.ifm_status & IFM_ACTIVE) != 0;
            }
          }
        }

        order.push_back(name);
        it = byName.emplace(name, std::move(snap)).first;
      }

      if (ifa->ifa_addr != nullptr && ifa->ifa_addr->sa_family == AF_INET && it->second.ipv4.empty()) {
        const auto* sin = reinterpret_cast<const struct sockaddr_in*>(ifa->ifa_addr);
        char addrBuf[INET_ADDRSTRLEN]{};
        if (::inet_ntop(AF_INET, &sin->sin_addr, addrBuf, sizeof(addrBuf)) != nullptr) {
          it->second.ipv4 = addrBuf;
        }
      }
    }

    res.interfaces.reserve(order.size());
    for (const auto& name : order) {
      auto& snap = byName[name];
      if (!snap.isWireless && !isEthernetLinkByName[name]) {
        continue;
      }
      res.interfaces.push_back(std::move(snap));
    }
    return res;
  }

  std::optional<freebsd_network::Ioctl80211Info> freebsdProbe80211State(const std::string& ifname) {
    const int sock = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (sock < 0) {
      return std::nullopt;
    }

    freebsd_network::Ioctl80211Info info;
    std::array<char, IEEE80211_NWID_LEN + 1> ssidBuf{};
    int ssidLen = 0;
    if (::lib80211_get80211len(sock, ifname.c_str(), IEEE80211_IOC_SSID, ssidBuf.data(), IEEE80211_NWID_LEN, &ssidLen)
            == 0
        && ssidLen > 0) {
      const std::size_t safeLen = std::min<std::size_t>(static_cast<std::size_t>(ssidLen), IEEE80211_NWID_LEN);
      info.ssid.assign(ssidBuf.data(), ::strnlen(ssidBuf.data(), safeLen));
    }

    std::array<std::uint8_t, IEEE80211_ADDR_LEN> bssid{};
    bool hasBssid = false;
    if (::lib80211_get80211(sock, ifname.c_str(), IEEE80211_IOC_BSSID, bssid.data(), static_cast<int>(bssid.size()))
        == 0) {
      hasBssid = std::ranges::any_of(bssid, [](std::uint8_t b) { return b != 0U; });
      if (hasBssid) {
        info.bssid = std::format(
            "{:02x}:{:02x}:{:02x}:{:02x}:{:02x}:{:02x}", bssid[0], bssid[1], bssid[2], bssid[3], bssid[4], bssid[5]
        );
      }
    }

    struct ieee80211_channel chan{};
    if (::lib80211_get80211(sock, ifname.c_str(), IEEE80211_IOC_CURCHAN, &chan, static_cast<int>(sizeof(chan))) == 0) {
      info.frequencyMhz = chan.ic_freq;
    }

    if (hasBssid) {
      std::vector<std::uint8_t> staBuf(4096);
      auto* staReq = reinterpret_cast<struct ieee80211req_sta_req*>(staBuf.data());
      std::memcpy(staReq->is_u.macaddr, bssid.data(), IEEE80211_ADDR_LEN);
      int outLen = 0;
      const int minLen =
          static_cast<int>(offsetof(struct ieee80211req_sta_req, info) + sizeof(struct ieee80211req_sta_info));
      if (::lib80211_get80211len(
              sock, ifname.c_str(), IEEE80211_IOC_STA_INFO, staBuf.data(), static_cast<int>(staBuf.size()), &outLen
          ) == 0
          && outLen >= minLen) {
        const struct ieee80211req_sta_info& si = staReq->info[0];
        if (si.isi_noise == 0 && si.isi_rssi < 0) {
          info.rssiDbm = static_cast<int>(si.isi_rssi);
        } else {
          info.rssiDbm = static_cast<int>(si.isi_noise) + (static_cast<int>(si.isi_rssi) / 2);
        }
        info.hasRssi = true;
        if (info.frequencyMhz == 0 && si.isi_freq > 0) {
          info.frequencyMhz = si.isi_freq;
        }
      }
    }

    ::close(sock);
    return info;
  }

  std::vector<AccessPointInfo> freebsdProbe80211Scan(const std::string& ifname) {
    const int sock = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (sock < 0) {
      return {};
    }

    std::vector<std::uint8_t> buf(24U * 1024U);
    int outLen = 0;
    const int rc = ::lib80211_get80211len(
        sock, ifname.c_str(), IEEE80211_IOC_SCAN_RESULTS, buf.data(), static_cast<int>(buf.size()), &outLen
    );
    ::close(sock);
    if (rc != 0 || outLen <= 0) {
      return {};
    }

    std::vector<AccessPointInfo> results;
    std::size_t off = 0;
    const auto total = static_cast<std::size_t>(outLen);
    while (off + sizeof(struct ieee80211req_scan_result) <= total) {
      const auto* sr = reinterpret_cast<const struct ieee80211req_scan_result*>(buf.data() + off);
      if (sr->isr_len < sizeof(struct ieee80211req_scan_result) || off + sr->isr_len > total) {
        break;
      }

      const std::size_t entryEnd = off + sr->isr_len;
      const std::size_t ssidStart = off + sr->isr_ie_off;
      const std::size_t ieStart = ssidStart + sr->isr_ssid_len + sr->isr_meshid_len;
      if (sr->isr_ie_off >= sizeof(*sr) && ssidStart + sr->isr_ssid_len <= entryEnd && sr->isr_ssid_len > 0) {
        std::string ssid(reinterpret_cast<const char*>(buf.data() + ssidStart), sr->isr_ssid_len);
        if (!ssid.empty()) {
          std::span<const std::uint8_t> ieSpan;
          if (ieStart + sr->isr_ie_len <= entryEnd && sr->isr_ie_len > 0) {
            ieSpan = std::span<const std::uint8_t>(buf.data() + ieStart, sr->isr_ie_len);
          }

          const bool privacyBit = (sr->isr_capinfo & IEEE80211_CAPINFO_PRIVACY) != 0U;
          const auto [secured, km] = freebsd_network::parseRsnWpaIes(ieSpan, privacyBit);
          const int dbm = (sr->isr_noise == 0 && sr->isr_rssi < 0)
              ? static_cast<int>(sr->isr_rssi)
              : (static_cast<int>(sr->isr_noise) + (static_cast<int>(sr->isr_rssi) / 2));

          AccessPointInfo ap;
          ap.path = std::format(
              "{:02x}:{:02x}:{:02x}:{:02x}:{:02x}:{:02x}", sr->isr_bssid[0], sr->isr_bssid[1], sr->isr_bssid[2],
              sr->isr_bssid[3], sr->isr_bssid[4], sr->isr_bssid[5]
          );
          ap.devicePath = ifname;
          ap.ssid = std::move(ssid);
          ap.strength = freebsd_network::rssiDbmToPercent(dbm);
          ap.secured = secured;
          ap.keyManagement = km;
          results.push_back(std::move(ap));
        }
      }

      off += sr->isr_len;
    }

    return results;
  }

  std::optional<std::string> freebsdWpaControl(const std::string& ifname, const std::string& cmd) {
    static std::atomic<std::size_t> s_seq{0};
    const std::size_t seq = ++s_seq;
    const std::string serverPath = std::format("{}/{}", kWpaCtrlDir, ifname);
    if (serverPath.size() >= sizeof(sockaddr_un{}.sun_path)) {
      return std::nullopt;
    }

    ScopedUnlink pathGuard;
    const char* runtimeDir = ::getenv("XDG_RUNTIME_DIR");
    if (runtimeDir != nullptr && runtimeDir[0] == '/') {
      const std::string candidate = std::format("{}/noctalia-wpa-{}-{}.sock", runtimeDir, ::getpid(), seq);
      if (candidate.size() < sizeof(sockaddr_un{}.sun_path)) {
        pathGuard.path = candidate;
      }
    }
    if (pathGuard.path.empty()) {
      std::array<char, 32> tmpl{{"/tmp/noctalia-wpa-XXXXXX"}};
      const char* createdDir = ::mkdtemp(tmpl.data());
      if (createdDir == nullptr) {
        return std::nullopt;
      }
      pathGuard.dir = createdDir;
      pathGuard.path = std::format("{}/c.sock", createdDir);
      if (pathGuard.path.size() >= sizeof(sockaddr_un{}.sun_path)) {
        return std::nullopt;
      }
    }

    const ScopedFd fdGuard{::socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0)};
    if (fdGuard.fd < 0) {
      return std::nullopt;
    }

    ::unlink(pathGuard.path.c_str());
    struct sockaddr_un local{};
    local.sun_family = AF_UNIX;
    std::strncpy(local.sun_path, pathGuard.path.c_str(), sizeof(local.sun_path) - 1U);
    if (::bind(fdGuard.fd, reinterpret_cast<const struct sockaddr*>(&local), sizeof(local)) != 0) {
      return std::nullopt;
    }
    ::chmod(pathGuard.path.c_str(), 0600);

    struct timeval tv{};
    tv.tv_sec = 0;
    tv.tv_usec = 300000;
    ::setsockopt(fdGuard.fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    struct sockaddr_un dest{};
    dest.sun_family = AF_UNIX;
    std::strncpy(dest.sun_path, serverPath.c_str(), sizeof(dest.sun_path) - 1U);
    if (::connect(fdGuard.fd, reinterpret_cast<const struct sockaddr*>(&dest), sizeof(dest)) != 0) {
      return std::nullopt;
    }

    ssize_t sent = -1;
    do {
      sent = ::send(fdGuard.fd, cmd.data(), cmd.size(), 0);
    } while (sent < 0 && errno == EINTR);
    if (sent != static_cast<ssize_t>(cmd.size())) {
      return std::nullopt;
    }

    std::array<char, 16384> buf{};
    struct iovec iov{};
    iov.iov_base = buf.data();
    iov.iov_len = buf.size();
    struct msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;

    ssize_t n = -1;
    do {
      msg.msg_flags = 0;
      n = ::recvmsg(fdGuard.fd, &msg, 0);
    } while (n < 0 && errno == EINTR);

    if (n <= 0 || (msg.msg_flags & MSG_TRUNC) != 0) {
      return std::nullopt;
    }
    return std::string(buf.data(), static_cast<std::size_t>(n));
  }

  bool freebsdTriggerIfconfigScan(const std::string& ifname) {
    const int sock = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (sock < 0) {
      return false;
    }
    struct ieee80211_scan_req sr{};
    sr.sr_flags = IEEE80211_IOC_SCAN_ACTIVE | IEEE80211_IOC_SCAN_NOPICK | IEEE80211_IOC_SCAN_ONCE;
    sr.sr_duration = IEEE80211_IOC_SCAN_FOREVER;
    sr.sr_nssid = 0;
    const int rc = ::lib80211_set80211(sock, ifname.c_str(), IEEE80211_IOC_SCAN_REQ, 0, sizeof(sr), &sr);
    ::close(sock);
    return rc == 0;
  }

  bool freebsdSetInterfaceUp(const std::string& ifname, bool up) {
    const int sock = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (sock < 0) {
      return false;
    }
    struct ifreq ifr{};
    std::strncpy(ifr.ifr_name, ifname.c_str(), sizeof(ifr.ifr_name) - 1U);
    if (::ioctl(sock, SIOCGIFFLAGS, &ifr) != 0) {
      ::close(sock);
      return false;
    }
    unsigned int flags =
        (static_cast<unsigned int>(ifr.ifr_flags) & 0xFFFFU) | (static_cast<unsigned int>(ifr.ifr_flagshigh) << 16U);
    if (up) {
      flags |= IFF_UP;
    } else {
      flags &= ~static_cast<unsigned int>(IFF_UP);
    }
    ifr.ifr_flags = static_cast<short>(flags & 0xFFFFU);
    ifr.ifr_flagshigh = static_cast<short>((flags >> 16U) & 0xFFFFU);
    const int rc = ::ioctl(sock, SIOCSIFFLAGS, &ifr);
    ::close(sock);
    return rc == 0;
  }

  int freebsdOpenRouteSocket() { return ::socket(PF_ROUTE, SOCK_RAW | SOCK_NONBLOCK | SOCK_CLOEXEC, 0); }
#endif

} // namespace

namespace freebsd_network {

  std::uint8_t rssiDbmToPercent(int dbm) noexcept {
    if (dbm <= -100) {
      return 0;
    }
    if (dbm >= -50) {
      return 100;
    }
    return static_cast<std::uint8_t>(2 * (dbm + 100));
  }

  std::string decodeWpaSsid(std::string_view escaped) {
    std::string out;
    out.reserve(escaped.size());
    for (std::size_t idx = 0; idx < escaped.size(); ++idx) {
      if (escaped[idx] != '\\' || idx + 1 >= escaped.size()) {
        out.push_back(escaped[idx]);
        continue;
      }
      const char next = escaped[idx + 1];
      switch (next) {
      case '\\':
        out.push_back('\\');
        ++idx;
        break;
      case '"':
        out.push_back('"');
        ++idx;
        break;
      case 'n':
        out.push_back('\n');
        ++idx;
        break;
      case 'r':
        out.push_back('\r');
        ++idx;
        break;
      case 't':
        out.push_back('\t');
        ++idx;
        break;
      case 'e':
        out.push_back('\x1b');
        ++idx;
        break;
      case 'x':
        if (idx + 3 < escaped.size()) {
          const int hi = hexDigitValue(escaped[idx + 2]);
          const int lo = hexDigitValue(escaped[idx + 3]);
          if (hi >= 0 && lo >= 0) {
            out.push_back(static_cast<char>((hi << 4) | lo));
            idx += 3;
            break;
          }
        }
        out.push_back('\\');
        break;
      default:
        out.push_back('\\');
        break;
      }
    }
    return out;
  }

  WpaStatusInfo parseWpaStatus(std::string_view text) {
    WpaStatusInfo info;
    std::size_t pos = 0;
    while (pos < text.size()) {
      const std::size_t eol = text.find('\n', pos);
      const std::string_view line = text.substr(pos, eol == std::string_view::npos ? text.size() - pos : eol - pos);
      pos = eol == std::string_view::npos ? text.size() : eol + 1;

      const std::size_t eq = line.find('=');
      if (eq == std::string_view::npos) {
        continue;
      }
      const std::string_view key = line.substr(0, eq);
      std::string_view rawVal = line.substr(eq + 1);
      while (!rawVal.empty() && rawVal.back() == '\r') {
        rawVal.remove_suffix(1);
      }
      const std::string val = trimView(rawVal);

      if (key == "wpa_state") {
        info.wpaState = toLowerCopy(val);
      } else if (key == "ssid") {
        info.ssid = decodeWpaSsid(rawVal);
      } else if (key == "bssid") {
        info.bssid = toLowerCopy(val);
      } else if (key == "ip_address") {
        info.ipAddress = val;
      } else if (key == "key_mgmt") {
        info.keyMgmt = val;
      } else if (key == "freq") {
        info.frequencyMhz = parseUnsignedPrefix(val);
      }
    }
    return info;
  }

  std::vector<AccessPointInfo> parseWpaScanResults(std::string_view text) {
    std::vector<AccessPointInfo> results;
    std::size_t pos = 0;
    bool firstLine = true;
    while (pos < text.size()) {
      const std::size_t eol = text.find('\n', pos);
      const std::string_view rawLine = text.substr(pos, eol == std::string_view::npos ? text.size() - pos : eol - pos);
      pos = eol == std::string_view::npos ? text.size() : eol + 1;

      std::string_view line = rawLine;
      while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
        line.remove_suffix(1);
      }
      if (line.empty()) {
        continue;
      }
      if (firstLine && line.starts_with("bssid")) {
        firstLine = false;
        continue;
      }
      firstLine = false;

      // Tab-separated columns: bssid \t frequency \t signal \t flags \t ssid
      std::array<std::string_view, 5> cols{};
      std::size_t colIdx = 0;
      std::size_t start = 0;
      while (colIdx < 4) {
        const std::size_t tab = line.find('\t', start);
        if (tab == std::string_view::npos) {
          break;
        }
        cols[colIdx++] = line.substr(start, tab - start);
        start = tab + 1;
      }
      if (colIdx < 4) {
        continue;
      }
      cols[4] = line.substr(start);
      if (cols[4].empty()) {
        continue;
      }

      const int signalDbm = parseSignedPrefix(cols[2], -100);
      const std::string flagsUpper = [&] {
        std::string u;
        u.reserve(cols[3].size());
        for (const char rawCh : cols[3]) {
          const auto ch = static_cast<unsigned char>(rawCh);
          u.push_back(static_cast<char>(std::toupper(ch)));
        }
        return u;
      }();
      const auto [secured, km] = securityFromWpaFlags(flagsUpper);

      AccessPointInfo ap;
      ap.path = std::string(cols[0]);
      ap.ssid = decodeWpaSsid(cols[4]);
      if (ap.ssid.empty()) {
        continue;
      }
      ap.strength = rssiDbmToPercent(signalDbm);
      ap.secured = secured;
      ap.keyManagement = km;
      results.push_back(std::move(ap));
    }
    return results;
  }

  std::vector<WpaSavedNetwork> parseWpaListNetworks(std::string_view text) {
    std::vector<WpaSavedNetwork> out;
    std::size_t pos = 0;
    bool firstLine = true;
    while (pos < text.size()) {
      const std::size_t eol = text.find('\n', pos);
      const std::string_view rawLine = text.substr(pos, eol == std::string_view::npos ? text.size() - pos : eol - pos);
      pos = eol == std::string_view::npos ? text.size() : eol + 1;

      std::string_view line = rawLine;
      while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
        line.remove_suffix(1);
      }
      if (line.empty()) {
        continue;
      }
      if (firstLine && line.starts_with("network id")) {
        firstLine = false;
        continue;
      }
      firstLine = false;

      const std::size_t t1 = line.find('\t');
      if (t1 == std::string_view::npos) {
        continue;
      }
      const std::size_t t2 = line.find('\t', t1 + 1);
      if (t2 == std::string_view::npos) {
        continue;
      }
      const std::size_t t3 = line.find('\t', t2 + 1);

      int netId = -1;
      const auto [ptr, ec] = std::from_chars(line.data(), line.data() + t1, netId);
      if (ec != std::errc{} || ptr != line.data() + t1 || netId < 0) {
        continue;
      }

      const std::string ssid = decodeWpaSsid(line.substr(t1 + 1, t2 - (t1 + 1)));
      if (ssid.empty()) {
        continue;
      }
      const std::string_view flags = t3 == std::string_view::npos ? std::string_view{} : line.substr(t3 + 1);
      out.push_back(
          WpaSavedNetwork{
              .id = netId,
              .ssid = ssid,
              .current = flags.contains("CURRENT"),
          }
      );
    }
    return out;
  }

  std::pair<bool, network_manager_security::KeyManagement>
  parseRsnWpaIes(std::span<const std::uint8_t> ies, bool privacyBit) {
    std::uint32_t rsnFlags = 0U;
    bool foundWpaOrRsn = false;

    auto readU16Le = [](std::span<const std::uint8_t> span, std::size_t off) noexcept {
      return static_cast<std::uint16_t>(
          static_cast<unsigned>(span[off]) | (static_cast<unsigned>(span[off + 1]) << 8U)
      );
    };

    std::size_t pos = 0;
    while (pos + 2 <= ies.size()) {
      const std::uint8_t elemId = ies[pos];
      const std::uint8_t elemLen = ies[pos + 1];
      pos += 2;
      if (pos + elemLen > ies.size()) {
        break;
      }
      const auto payload = ies.subspan(pos, elemLen);
      pos += elemLen;

      // IEEE 802.11 RSN IE (48): version(2) + group_cipher(4) + pairwise_cnt(2) + pairwise(4*m) + akm_cnt(2) + akms
      if (elemId == 48U && payload.size() >= 8) {
        foundWpaOrRsn = true;
        const std::uint16_t pairwiseCount = readU16Le(payload, 6);
        const std::size_t akmCountOff = 8U + static_cast<std::size_t>(pairwiseCount) * 4U;
        if (akmCountOff + 2U <= payload.size()) {
          const std::uint16_t akmCount = readU16Le(payload, akmCountOff);
          const std::size_t akmBytesOff = akmCountOff + 2U;
          const std::size_t akmBytesLen = static_cast<std::size_t>(akmCount) * 4U;
          if (akmBytesOff + akmBytesLen <= payload.size()) {
            classifyRsnAkms(payload.subspan(akmBytesOff, akmBytesLen), rsnFlags);
          }
        }
      } else if (
          elemId == 221U
          && payload.size() >= 14
          && payload[0] == 0x00U
          && payload[1] == 0x50U
          && payload[2] == 0xF2U
          && payload[3] == 0x01U
      ) {
        // Legacy WPA1 Vendor IE (00:50:F2:01): ver(2) + mcast(4) + ucast_cnt(2) + ucasts(4*m) + akm_cnt(2) + akms
        foundWpaOrRsn = true;
        const std::uint16_t ucastCount = readU16Le(payload, 10);
        const std::size_t akmCountOff = 12U + static_cast<std::size_t>(ucastCount) * 4U;
        std::uint32_t wpa1Flags = 0U;
        if (akmCountOff + 2U <= payload.size()) {
          const std::uint16_t akmCount = readU16Le(payload, akmCountOff);
          const std::size_t akmBytesOff = akmCountOff + 2U;
          const std::size_t akmBytesLen = static_cast<std::size_t>(akmCount) * 4U;
          if (akmBytesOff + akmBytesLen <= payload.size()) {
            const auto akms = payload.subspan(akmBytesOff, akmBytesLen);
            for (std::size_t off = 0; off + 4 <= akms.size(); off += 4) {
              if (akms[off] == 0x00U && akms[off + 1] == 0x50U && akms[off + 2] == 0xF2U) {
                if (akms[off + 3] == 1U) {
                  wpa1Flags |= network_manager_security::kNm80211ApSecKeyMgmt8021X;
                } else if (akms[off + 3] == 2U) {
                  wpa1Flags |= network_manager_security::kNm80211ApSecKeyMgmtPsk;
                }
              }
            }
          }
        }
        rsnFlags |= (wpa1Flags != 0U) ? wpa1Flags : network_manager_security::kNm80211ApSecKeyMgmtPsk;
      }
    }

    if (!foundWpaOrRsn) {
      return {privacyBit, network_manager_security::KeyManagement::Psk};
    }
    return {true, network_manager_security::keyManagementFor(rsnFlags)};
  }

  std::vector<AccessPointInfo> mergeAccessPoints(
      const std::vector<AccessPointInfo>& primary, const std::vector<AccessPointInfo>& secondary,
      std::string_view activeSsid
  ) {
    std::unordered_map<std::string, AccessPointInfo> bySsid;
    std::vector<std::string> order;

    auto ingest = [&](const AccessPointInfo& ap) {
      if (ap.ssid.empty()) {
        return;
      }
      auto it = bySsid.find(ap.ssid);
      if (it == bySsid.end()) {
        order.push_back(ap.ssid);
        AccessPointInfo copy = ap;
        copy.active = !activeSsid.empty() && copy.ssid == activeSsid;
        bySsid.emplace(copy.ssid, std::move(copy));
        return;
      }
      AccessPointInfo& existing = it->second;
      existing.strength = std::max(ap.strength, existing.strength);
      if (ap.secured && (!existing.secured || ap.keyManagement != network_manager_security::KeyManagement::Psk)) {
        existing.secured = ap.secured;
        existing.keyManagement = ap.keyManagement;
      }
      if (!activeSsid.empty() && existing.ssid == activeSsid) {
        existing.active = true;
      }
    };

    for (const auto& ap : primary) {
      ingest(ap);
    }
    for (const auto& ap : secondary) {
      ingest(ap);
    }

    std::vector<AccessPointInfo> merged;
    merged.reserve(order.size());
    for (const auto& ssid : order) {
      merged.push_back(std::move(bySsid[ssid]));
    }
    return merged;
  }

  NetworkState buildNetworkState(const NetworkSnapshot& snapshot) {
    NetworkState state;
    state.scanning = snapshot.scanning;

    bool anyWifiUp = false;
    const InterfaceSnapshot* firstWifi = nullptr;
    const InterfaceSnapshot* connectedWired = nullptr;
    const InterfaceSnapshot* connectedWifi = nullptr;
    const InterfaceSnapshot* associatingWifi = nullptr;
    const InterfaceSnapshot* defaultIface = nullptr;

    for (const auto& iface : snapshot.interfaces) {
      if (iface.name == snapshot.defaultRouteInterface) {
        defaultIface = &iface;
      }
      if (iface.isWireless) {
        if (firstWifi == nullptr) {
          firstWifi = &iface;
        }
        if (iface.isUp) {
          anyWifiUp = true;
        }
        if (iface.isUp && iface.mediaActive && (!iface.associatedSsid.empty() || !iface.ipv4.empty())) {
          if (connectedWifi == nullptr) {
            connectedWifi = &iface;
          }
        } else if (iface.associating && associatingWifi == nullptr) {
          associatingWifi = &iface;
        }
      } else {
        if (iface.isUp && iface.mediaActive && !iface.ipv4.empty() && connectedWired == nullptr) {
          connectedWired = &iface;
        }
      }
    }

    state.wirelessEnabled = snapshot.wirelessEnabledOverride.value_or(anyWifiUp);

    auto applyWired = [&](const InterfaceSnapshot& iface) {
      state.kind = NetworkConnectivity::Wired;
      state.connected = !iface.ipv4.empty() && iface.mediaActive && iface.isUp;
      state.interfaceName = iface.name;
      state.ipv4 = iface.ipv4;
    };

    auto applyWifi = [&](const InterfaceSnapshot& iface, bool fullyConnected) {
      state.kind = NetworkConnectivity::Wireless;
      state.connected = fullyConnected && !iface.ipv4.empty();
      state.resolving =
          !state.connected && (iface.associating || (!iface.associatedSsid.empty() && iface.ipv4.empty()));
      state.interfaceName = iface.name;
      state.ssid = iface.associatedSsid;
      state.ipv4 = iface.ipv4;
      state.signalStrength = signalStrengthForSnapshot(iface);
      state.frequencyMhz = iface.frequencyMhz;
    };

    if (defaultIface != nullptr && defaultIface->isUp && defaultIface->mediaActive && !defaultIface->ipv4.empty()) {
      if (defaultIface->isWireless) {
        applyWifi(*defaultIface, true);
      } else {
        applyWired(*defaultIface);
      }
      return state;
    }

    if (connectedWired != nullptr) {
      applyWired(*connectedWired);
      return state;
    }

    if (connectedWifi != nullptr) {
      applyWifi(*connectedWifi, true);
      return state;
    }

    if (associatingWifi != nullptr) {
      applyWifi(*associatingWifi, false);
      return state;
    }

    if (firstWifi != nullptr) {
      state.kind = NetworkConnectivity::None;
      state.interfaceName = firstWifi->name;
      return state;
    }

    if (!snapshot.interfaces.empty()) {
      state.kind = NetworkConnectivity::None;
      state.interfaceName = snapshot.interfaces.front().name;
    }
    return state;
  }

} // namespace freebsd_network

FreebsdNetworkOps FreebsdNetworkService::defaultOps() {
#ifdef __FreeBSD__
  return FreebsdNetworkOps{
      .probeInterfaces = freebsdProbeInterfaces,
      .probe80211State = freebsdProbe80211State,
      .probe80211Scan = freebsdProbe80211Scan,
      .wpaControl = freebsdWpaControl,
      .triggerIfconfigScan = freebsdTriggerIfconfigScan,
      .setInterfaceUp = freebsdSetInterfaceUp,
      .openRouteSocket = freebsdOpenRouteSocket,
  };
#else
  return FreebsdNetworkOps{
      .probeInterfaces = [] { return freebsd_network::InterfaceProbeResult{}; },
      .probe80211State = [](const std::string&) -> std::optional<freebsd_network::Ioctl80211Info> {
        return std::nullopt;
      },
      .probe80211Scan = [](const std::string&) -> std::vector<AccessPointInfo> { return {}; },
      .wpaControl = [](const std::string&, const std::string&) -> std::optional<std::string> { return std::nullopt; },
      .triggerIfconfigScan = [](const std::string&) { return false; },
      .setInterfaceUp = [](const std::string&, bool) { return false; },
      .openRouteSocket = [] { return -1; },
  };
#endif
}

FreebsdNetworkService::FreebsdNetworkService(FreebsdNetworkOps ops) : m_ops(std::move(ops)) {
  if (m_ops.openRouteSocket) {
    m_routeFd = m_ops.openRouteSocket();
  }
  rebuildState(NetworkChangeOrigin::External, false);
}

FreebsdNetworkService::~FreebsdNetworkService() {
  m_routeDebounceTimer.stop();
  m_scanSettleTimer.stop();
  if (m_routeFd >= 0) {
    ::close(m_routeFd);
    m_routeFd = -1;
  }
}

void FreebsdNetworkService::setChangeCallback(ChangeCallback callback) { m_changeCallback = std::move(callback); }

void FreebsdNetworkService::refresh() { rebuildState(NetworkChangeOrigin::External, false); }

void FreebsdNetworkService::dispatchWatch() {
  if (m_routeFd < 0) {
    return;
  }
  std::array<char, 2048> drainBuf{};
  for (;;) {
    const ssize_t n = ::read(m_routeFd, drainBuf.data(), drainBuf.size());
    if (n > 0) {
      continue;
    }
    if (n < 0 && errno == EINTR) {
      continue;
    }
    if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
      ::close(m_routeFd);
      m_routeFd = -1;
      return;
    }
    break;
  }

  m_routeDebounceTimer.start(kRouteDebounceDelay, [this] { rebuildState(NetworkChangeOrigin::External, false); });
}

void FreebsdNetworkService::schedulePostActionRefresh(std::chrono::milliseconds delay) {
  m_scanSettleTimer.start(delay, [this] {
    m_scanning = false;
    rebuildState(NetworkChangeOrigin::External, false);
  });
}

void FreebsdNetworkService::rebuildState(NetworkChangeOrigin origin, bool forceNotify) {
  freebsd_network::InterfaceProbeResult probed =
      m_ops.probeInterfaces ? m_ops.probeInterfaces() : freebsd_network::InterfaceProbeResult{};

  std::vector<AccessPointInfo> wpaAps;
  std::vector<AccessPointInfo> ioctlAps;
  std::vector<freebsd_network::WpaSavedNetwork> savedNetworks;

  for (auto& iface : probed.interfaces) {
    if (!iface.isWireless) {
      continue;
    }

    if (m_ops.probe80211State) {
      if (const auto ioctlInfo = m_ops.probe80211State(iface.name); ioctlInfo.has_value()) {
        if (!ioctlInfo->ssid.empty()) {
          iface.associatedSsid = ioctlInfo->ssid;
        }
        if (ioctlInfo->frequencyMhz > 0) {
          iface.frequencyMhz = ioctlInfo->frequencyMhz;
        }
        if (ioctlInfo->hasRssi) {
          iface.rssiDbm = ioctlInfo->rssiDbm;
          iface.hasRssi = true;
        }
      }
    }

    if (m_ops.wpaControl) {
      if (const auto statusText = m_ops.wpaControl(iface.name, "STATUS"); statusText.has_value()) {
        const auto wpaStatus = freebsd_network::parseWpaStatus(*statusText);
        if (wpaStatus.wpaState == "associating"
            || wpaStatus.wpaState == "authenticating"
            || wpaStatus.wpaState == "scanning"
            || wpaStatus.wpaState == "4way_handshake"
            || wpaStatus.wpaState == "group_handshake"
            || wpaStatus.wpaState == "associated") {
          iface.associating = true;
        }
        if (iface.associatedSsid.empty() && !wpaStatus.ssid.empty()) {
          iface.associatedSsid = wpaStatus.ssid;
        }
        if (iface.frequencyMhz == 0 && wpaStatus.frequencyMhz > 0) {
          iface.frequencyMhz = wpaStatus.frequencyMhz;
        }
        if (iface.ipv4.empty() && !wpaStatus.ipAddress.empty()) {
          iface.ipv4 = wpaStatus.ipAddress;
        }
      }

      if (const auto listText = m_ops.wpaControl(iface.name, "LIST_NETWORKS"); listText.has_value()) {
        auto nets = freebsd_network::parseWpaListNetworks(*listText);
        for (auto& net : nets) {
          net.ifname = iface.name;
        }
        savedNetworks.insert(savedNetworks.end(), nets.begin(), nets.end());
      }

      if (const auto scanText = m_ops.wpaControl(iface.name, "SCAN_RESULTS"); scanText.has_value()) {
        auto parsed = freebsd_network::parseWpaScanResults(*scanText);
        wpaAps.insert(wpaAps.end(), parsed.begin(), parsed.end());
      }
    }

    if (m_ops.probe80211Scan) {
      auto parsed = m_ops.probe80211Scan(iface.name);
      ioctlAps.insert(ioctlAps.end(), parsed.begin(), parsed.end());
    }
  }

  m_interfaces = probed.interfaces;
  m_available = !m_interfaces.empty();
  m_canActivateWired = std::ranges::any_of(m_interfaces, [](const freebsd_network::InterfaceSnapshot& iface) {
    return !iface.isWireless && (!iface.isUp || !iface.mediaActive || iface.ipv4.empty());
  });
  m_savedNetworks = std::move(savedNetworks);

  const freebsd_network::NetworkSnapshot snap{
      .defaultRouteInterface = std::move(probed.defaultRouteInterface),
      .interfaces = m_interfaces,
      .accessPoints = {},
      .savedNetworks = m_savedNetworks,
      .wirelessEnabledOverride = m_wirelessEnabledOverride,
      .scanning = m_scanning,
  };
  NetworkState nextState = freebsd_network::buildNetworkState(snap);
  std::vector<AccessPointInfo> nextAps = freebsd_network::mergeAccessPoints(wpaAps, ioctlAps, nextState.ssid);

  const bool changed = !m_hasStateSnapshot || forceNotify || nextState != m_state || nextAps != m_accessPoints;
  m_state = std::move(nextState);
  m_accessPoints = std::move(nextAps);
  m_hasStateSnapshot = true;

  if (changed && m_changeCallback) {
    m_changeCallback(m_state, origin);
  }
}

std::string FreebsdNetworkService::primaryWirelessInterface() const {
  for (const auto& iface : m_interfaces) {
    if (iface.isWireless) {
      return iface.name;
    }
  }
  return {};
}

std::string FreebsdNetworkService::primaryWiredInterface() const {
  for (const auto& iface : m_interfaces) {
    if (!iface.isWireless) {
      return iface.name;
    }
  }
  return {};
}

bool FreebsdNetworkService::sendControlOk(const std::string& ifname, const std::string& cmd) const {
  if (!m_ops.wpaControl) {
    return false;
  }
  const auto reply = m_ops.wpaControl(ifname, cmd);
  return reply.has_value() && trimView(*reply).starts_with("OK");
}

void FreebsdNetworkService::saveConfigBestEffort(const std::string& ifname) const {
  if (!sendControlOk(ifname, "SAVE_CONFIG")) {
    kLog.debug("wpa_supplicant SAVE_CONFIG failed on '{}' (non-fatal)", ifname);
  }
}

void FreebsdNetworkService::requestScan() {
  const std::string wlan = primaryWirelessInterface();
  if (wlan.empty()) {
    return;
  }

  bool triggered = false;
  if (m_ops.wpaControl) {
    if (const auto reply = m_ops.wpaControl(wlan, "SCAN"); reply.has_value()) {
      const std::string trimmed = trimView(*reply);
      triggered = trimmed.starts_with("OK") || trimmed.contains("FAIL-BUSY");
    }
  }
  if (!triggered && m_ops.triggerIfconfigScan) {
    triggered = m_ops.triggerIfconfigScan(wlan);
  }

  if (triggered) {
    m_scanning = true;
    rebuildState(NetworkChangeOrigin::Noctalia, true);
    schedulePostActionRefresh(kPostScanRefreshDelay);
  }
}

bool FreebsdNetworkService::activateAccessPoint(const AccessPointInfo& ap) {
  const std::string wlan = !ap.devicePath.empty() ? ap.devicePath : primaryWirelessInterface();
  if (wlan.empty() || ap.ssid.empty() || !m_ops.wpaControl) {
    return false;
  }

  for (const auto& net : m_savedNetworks) {
    if (net.ssid == ap.ssid && (net.ifname.empty() || net.ifname == wlan)) {
      if (!sendControlOk(wlan, std::format("SELECT_NETWORK {}", net.id))) {
        return false;
      }
      if (m_wirelessEnabledOverride != false) {
        (void)sendControlOk(wlan, "ENABLE_NETWORK all");
      }
      m_wirelessEnabledOverride.reset();
      rebuildState(NetworkChangeOrigin::Noctalia, true);
      schedulePostActionRefresh(kPostConnectRefreshDelay);
      return true;
    }
  }

  if (!ap.requiresCredentials()) {
    return activateAccessPoint(ap, "");
  }
  return false;
}

bool FreebsdNetworkService::activateAccessPoint(const AccessPointInfo& ap, const std::string& psk) {
  using KM = network_manager_security::KeyManagement;
  const std::string wlan = !ap.devicePath.empty() ? ap.devicePath : primaryWirelessInterface();
  if (wlan.empty() || ap.ssid.empty() || !m_ops.wpaControl) {
    return false;
  }
  if (ap.keyManagement == KM::Enterprise || ap.keyManagement == KM::EnterpriseSuiteB) {
    return false;
  }
  if (ap.secured && ap.requiresCredentials() && psk.empty()) {
    return false;
  }

  const auto idReply = m_ops.wpaControl(wlan, "ADD_NETWORK");
  if (!idReply.has_value()) {
    return false;
  }
  int netId = -1;
  const std::string trimmedId = trimView(*idReply);
  const auto [ptr, ec] = std::from_chars(trimmedId.data(), trimmedId.data() + trimmedId.size(), netId);
  if (ec != std::errc{} || ptr != trimmedId.data() + trimmedId.size() || netId < 0) {
    return false;
  }

  auto abortNetwork = [&] { (void)m_ops.wpaControl(wlan, std::format("REMOVE_NETWORK {}", netId)); };

  const std::string ssidHex = hexEncodeBytes(ap.ssid);
  if (!sendControlOk(wlan, std::format("SET_NETWORK {} ssid {}", netId, ssidHex))) {
    abortNetwork();
    return false;
  }

  if (!ap.secured || ap.keyManagement == KM::Owe) {
    const char* keyMgmt = ap.keyManagement == KM::Owe ? "OWE" : "NONE";
    if (!sendControlOk(wlan, std::format("SET_NETWORK {} key_mgmt {}", netId, keyMgmt))) {
      abortNetwork();
      return false;
    }
  } else {
    const auto formattedPsk = formatPskWpaValue(psk);
    if (!formattedPsk.has_value()) {
      abortNetwork();
      return false;
    }
    const char* keyMgmt = ap.keyManagement == KM::Sae ? "SAE" : "WPA-PSK";
    if (!sendControlOk(wlan, std::format("SET_NETWORK {} key_mgmt {}", netId, keyMgmt))
        || !sendControlOk(wlan, std::format("SET_NETWORK {} psk {}", netId, *formattedPsk))) {
      abortNetwork();
      return false;
    }
  }

  if (!sendControlOk(wlan, std::format("SELECT_NETWORK {}", netId))
      || !sendControlOk(wlan, std::format("ENABLE_NETWORK {}", netId))) {
    abortNetwork();
    return false;
  }

  if (m_wirelessEnabledOverride != false) {
    (void)sendControlOk(wlan, "ENABLE_NETWORK all");
    saveConfigBestEffort(wlan);
  }
  m_wirelessEnabledOverride.reset();
  rebuildState(NetworkChangeOrigin::Noctalia, true);
  schedulePostActionRefresh(kPostConnectRefreshDelay);
  return true;
}

bool FreebsdNetworkService::activateWiredConnection() {
  const std::string wired = primaryWiredInterface();
  if (wired.empty() || !m_ops.setInterfaceUp) {
    return false;
  }
  if (!m_ops.setInterfaceUp(wired, true)) {
    return false;
  }
  rebuildState(NetworkChangeOrigin::Noctalia, true);
  return true;
}

void FreebsdNetworkService::setWirelessEnabled(bool enabled, WirelessEnabledCompletion onComplete) {
  const std::string wlan = primaryWirelessInterface();
  if (wlan.empty()) {
    if (onComplete) {
      onComplete(false);
    }
    return;
  }

  bool ok = false;
  if (enabled) {
    bool ifUpOk = false;
    if (m_ops.setInterfaceUp) {
      ifUpOk = m_ops.setInterfaceUp(wlan, true);
    }
    if (m_ops.wpaControl) {
      const bool enabledOk = sendControlOk(wlan, "ENABLE_NETWORK all");
      const bool reconnectOk = sendControlOk(wlan, "RECONNECT");
      ok = enabledOk || reconnectOk;
      if (ok) {
        (void)m_ops.wpaControl(wlan, "SCAN");
      }
    }
    if (!ok) {
      ok = ifUpOk;
    }
  } else {
    if (m_ops.wpaControl) {
      const bool discOk = sendControlOk(wlan, "DISCONNECT");
      const bool disOk = sendControlOk(wlan, "DISABLE_NETWORK all");
      ok = discOk || disOk;
    }
    if (!ok && m_ops.setInterfaceUp) {
      ok = m_ops.setInterfaceUp(wlan, false);
    }
  }

  if (ok) {
    m_wirelessEnabledOverride = enabled;
    m_scanning = enabled;
    if (enabled) {
      schedulePostActionRefresh(kPostScanRefreshDelay);
    }
    rebuildState(NetworkChangeOrigin::Noctalia, true);
  }

  if (onComplete) {
    onComplete(ok);
  }
}

void FreebsdNetworkService::disconnect() {
  if (m_state.kind == NetworkConnectivity::Wireless) {
    const std::string wlan = !m_state.interfaceName.empty() ? m_state.interfaceName : primaryWirelessInterface();
    if (!wlan.empty()) {
      (void)sendControlOk(wlan, "DISCONNECT");
    }
  } else if (m_state.kind == NetworkConnectivity::Wired && !m_state.interfaceName.empty() && m_ops.setInterfaceUp) {
    (void)m_ops.setInterfaceUp(m_state.interfaceName, false);
  }
  rebuildState(NetworkChangeOrigin::Noctalia, true);
}

void FreebsdNetworkService::forgetSsid(const std::string& ssid) {
  const std::string fallbackWlan = primaryWirelessInterface();
  if (ssid.empty() || !m_ops.wpaControl) {
    return;
  }
  std::vector<std::string> modifiedIfaces;
  for (const auto& net : m_savedNetworks) {
    if (net.ssid != ssid) {
      continue;
    }
    const std::string& targetWlan = !net.ifname.empty() ? net.ifname : fallbackWlan;
    if (!targetWlan.empty() && sendControlOk(targetWlan, std::format("REMOVE_NETWORK {}", net.id))) {
      if (std::ranges::find(modifiedIfaces, targetWlan) == modifiedIfaces.end()) {
        modifiedIfaces.push_back(targetWlan);
      }
    }
  }
  if (!modifiedIfaces.empty()) {
    if (m_wirelessEnabledOverride != false) {
      for (const auto& iface : modifiedIfaces) {
        saveConfigBestEffort(iface);
      }
    }
    rebuildState(NetworkChangeOrigin::Noctalia, true);
  }
}

bool FreebsdNetworkService::hasSavedConnection(const std::string& ssid) const {
  return std::ranges::any_of(m_savedNetworks, [&ssid](const freebsd_network::WpaSavedNetwork& net) {
    return net.ssid == ssid;
  });
}
