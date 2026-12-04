#pragma once

#include "config/toml.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class StateStore {
public:
  StateStore() = default;
  explicit StateStore(std::filesystem::path path);

  /// Encodes an arbitrary identifier into a valid `[a-z0-9_]` StateStore key using lowercase hex.
  static std::string encodeKey(std::string_view prefix, std::string_view raw, std::string_view suffix = {});

  void setPath(std::filesystem::path path);
  void load();

  const std::filesystem::path& path() const noexcept { return m_path; }
  const std::string& parseError() const noexcept { return m_parseError; }
  std::optional<bool> boolValue(std::string_view owner, std::string_view key) const;
  std::optional<std::int64_t> intValue(std::string_view owner, std::string_view key) const;
  std::optional<double> doubleValue(std::string_view owner, std::string_view key) const;
  std::optional<std::string> stringValue(std::string_view owner, std::string_view key) const;

  bool ownerValid(std::string_view owner) const;
  bool contains(std::string_view owner, std::string_view key) const;
  std::optional<std::vector<std::string>> stringArrayValue(std::string_view owner, std::string_view key) const;
  bool setStringArray(std::string_view owner, std::string_view key, const std::vector<std::string>& value);

  bool setBool(std::string_view owner, std::string_view key, bool value);
  bool setInt(std::string_view owner, std::string_view key, std::int64_t value);
  bool setDouble(std::string_view owner, std::string_view key, double value);
  bool setString(std::string_view owner, std::string_view key, std::string_view value);
  bool clearOwner(std::string_view owner);

private:
  [[nodiscard]] bool write();

  std::filesystem::path m_path;
  toml::table m_state;
  std::string m_parseError;
};
