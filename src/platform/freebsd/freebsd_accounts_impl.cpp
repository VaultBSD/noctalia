#include "platform/freebsd/freebsd_accounts_impl.h"

#include "core/log.h"

#include <array>
#include <cstdlib>
#include <filesystem>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace {

  constexpr Logger kLog("accounts");
  constexpr std::array<std::string_view, 2> kFaceCandidates = {".face", ".face.icon"};

  std::filesystem::path resolveHomeDir() {
    const char* home = std::getenv("HOME");
    if (home == nullptr || home[0] == '\0') {
      return {};
    }
    return std::filesystem::path(home);
  }

  std::string findExistingFaceFile() {
    const auto home = resolveHomeDir();
    if (home.empty()) {
      return {};
    }
    std::error_code ec;
    for (const auto rel : kFaceCandidates) {
      const auto candidate = home / rel;
      if (std::filesystem::is_regular_file(candidate, ec) && !ec) {
        return candidate.string();
      }
      ec.clear();
    }
    return {};
  }

} // namespace

FreebsdAccountsImpl::FreebsdAccountsImpl() {
  const uid_t uid = ::getuid();
  m_sessionUid = uid == static_cast<uid_t>(-1) ? 0 : uid;
  refreshIconFile();
  kLog.info("session user avatar path: {}", m_iconFile.empty() ? "<unset>" : m_iconFile);
}

void FreebsdAccountsImpl::setChangeCallback(ChangeCallback callback) { m_changeCallback = std::move(callback); }

bool FreebsdAccountsImpl::setIconFile(std::string_view filename) {
  if (filename.empty()) {
    kLog.warn("FreeBSD avatar update rejected: filename is empty");
    return false;
  }

  const auto home = resolveHomeDir();
  if (home.empty()) {
    kLog.warn("FreeBSD avatar update rejected: HOME is unset");
    return false;
  }

  std::error_code ec;
  const std::filesystem::path source{filename};
  if (!std::filesystem::is_regular_file(source, ec) || ec) {
    kLog.warn("FreeBSD avatar update rejected: '{}' is not a regular file", filename);
    return false;
  }

  const std::filesystem::path dest = home / ".face";
  const bool sameFile = std::filesystem::equivalent(source, dest, ec);
  ec.clear();
  if (!sameFile) {
    if (std::filesystem::is_symlink(dest, ec)) {
      std::filesystem::remove(dest, ec);
    }
    ec.clear();
    std::filesystem::copy_file(source, dest, std::filesystem::copy_options::overwrite_existing, ec);
    if (ec) {
      kLog.warn("failed to update '{}': {}", dest.string(), ec.message());
      return false;
    }
  }

  const std::string previousIconFile = m_iconFile;
  emitChangedIfNeeded(dest.string());
  if (m_iconFile == previousIconFile && m_changeCallback) {
    m_changeCallback();
  }
  return true;
}

void FreebsdAccountsImpl::refreshIconFile() { emitChangedIfNeeded(findExistingFaceFile()); }

void FreebsdAccountsImpl::emitChangedIfNeeded(std::string_view nextIconFile) {
  const std::string next(nextIconFile);
  if (next == m_iconFile) {
    return;
  }
  m_iconFile = next;
  if (m_changeCallback) {
    m_changeCallback();
  }
}
