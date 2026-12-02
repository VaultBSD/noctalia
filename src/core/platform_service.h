#pragma once

#include "core/poll_source.h"

#include <concepts>
#include <cstddef>
#include <memory>
#include <poll.h>
#include <vector>

namespace noctalia::platform {

#ifdef __FreeBSD__
  inline constexpr bool kIsFreebsd = true;
#else
  inline constexpr bool kIsFreebsd = false;
#endif

  /// Concept satisfied by platform services that expose a pollable watch file descriptor
  /// (for example PF_ROUTE, wpa_ctrl, devd, or kqueue/backlight monitors).
  template <typename T>
  concept HasWatchFd = requires(const T& constSvc, T& mutSvc) {
    { constSvc.watchFd() } -> std::convertible_to<int>;
    { mutSvc.dispatchWatch() } -> std::same_as<void>;
  };

  /// Compile-time generic service shell inheriting the selected backend ImplBase.
  /// Inheriting (rather than a `using` alias) keeps existing `class Service;` forward
  /// declarations valid while letting compile-time macros swap backend implementations.
  template <typename ImplBase> class ServiceShell : public ImplBase {
  public:
    using ImplType = ImplBase;
    using ImplBase::ImplBase;

    static constexpr bool kSupported = ImplBase::kSupported;
  };

  /// Dependent factory helper so non-template callers using `if constexpr`
  /// do not fail instantiation when an `ImplBase` lacks a default constructor.
  template <typename T> [[nodiscard]] std::unique_ptr<T> makeDefaultIfSupported() {
    if constexpr (T::kSupported && std::default_initializable<T>) {
      return std::make_unique<T>();
    } else {
      return nullptr;
    }
  }

  /// Generic PollSource adapter for any platform service satisfying HasWatchFd<T>.
  template <HasWatchFd T> class ServicePollSource final : public PollSource {
  public:
    explicit ServicePollSource(T& service) noexcept : m_service(service) {}

    void dispatch(const std::vector<pollfd>& fds, std::size_t startIdx) override {
      if (m_polledFd >= 0
          && startIdx < fds.size()
          && fds[startIdx].fd == m_polledFd
          && (fds[startIdx].revents & (POLLIN | POLLERR | POLLHUP)) != 0) {
        m_service.dispatchWatch();
      }
    }

  protected:
    void doAddPollFds(std::vector<pollfd>& fds) override {
      const int fd = m_service.watchFd();
      m_polledFd = fd >= 0 ? fd : -1;
      if (m_polledFd >= 0) {
        fds.push_back({.fd = m_polledFd, .events = POLLIN, .revents = 0});
      }
    }

  private:
    T& m_service;
    int m_polledFd = -1;
  };

} // namespace noctalia::platform
