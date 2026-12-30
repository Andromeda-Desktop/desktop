#include "config/state_store.h"

#include "core/log.h"
#include "protocols/async_file_writer.h"
#include "util/file_utils.h"

#include <algorithm>
#include <format>
#include <functional>
#include <sstream>
#include <utility>

namespace {
  constexpr Logger kLog("state");

  bool validStateIdentifier(std::string_view value) {
    if (value.empty()) {
      return false;
    }
    return std::ranges::all_of(value, [&](char c) {
      return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
    });
  }

  toml::table* ensureTable(toml::table& parent, std::string_view key) {
    if (auto* existing = parent.get_as<toml::table>(key)) {
      return existing;
    }
    if (parent.contains(key)) {
      kLog.warn("state owner {} is not a table; replacing it", key);
    }
    auto [it, _] = parent.insert_or_assign(key, toml::table{});
    return it->second.as_table();
  }

  std::string formatToml(const toml::table& table) {
    std::ostringstream out;
    out << toml::toml_formatter{
        table, toml::toml_formatter::default_flags & ~toml::format_flags::allow_literal_strings
    };
    return out.str();
  }

  // The state file under the first free name beside it, so an earlier damaged copy stays too.
  std::filesystem::path freeDamagedPath(const std::filesystem::path& file) {
    for (int number = 1;; ++number) {
      std::filesystem::path side = file;
      side += number == 1 ? std::string(".broken") : std::format(".broken-{}", number);
      std::error_code ec;
      if (!std::filesystem::exists(std::filesystem::symlink_status(side, ec))) {
        return side;
      }
    }
  }

  // Moves a state file that cannot be read out of the way of the next write. False when it is still there.
  bool keepDamagedFile(const std::filesystem::path& path) {
    const auto target = andromeda::resolveWriteTarget(path);
    if (!target.has_value()) {
      return false;
    }
    const std::filesystem::path side = freeDamagedPath(*target);
    std::error_code ec;
    std::filesystem::rename(*target, side, ec);
    if (ec == std::errc::no_such_file_or_directory) {
      return true;
    }
    if (ec) {
      kLog.warn("cannot keep the damaged {} as {}: {}", target->string(), side.string(), ec.message());
      return false;
    }
    kLog.warn("{} was damaged; it is kept as {} and a new one starts", target->string(), side.string());
    return true;
  }

  void secureStateFile(const std::filesystem::path& path) {
    std::error_code ec;
    if (!FileUtils::setPrivateFilePermissions(path, ec)) {
      kLog.warn("failed to secure {}: {}", path.string(), ec.message());
    }
  }
} // namespace

StateStore::StateStore(std::filesystem::path path) : m_path(std::move(path)) {}

void StateStore::setPath(std::filesystem::path path) { m_path = std::move(path); }

void StateStore::setSavedCallback(std::function<void(bool ok)> callback) { m_saved = std::move(callback); }

void StateStore::load() {
  m_state = toml::table{};
  m_parseError.clear();

  if (m_path.empty() || !std::filesystem::exists(m_path)) {
    return;
  }

  secureStateFile(m_path);

  kLog.info("loading {}", m_path.string());
  try {
    m_state = toml::parse_file(m_path.string());
  } catch (const toml::parse_error& e) {
    const auto& src = e.source();
    m_parseError = std::format(
        "{} line {}, column {}: {}", m_path.filename().string(), src.begin.line, src.begin.column, e.description()
    );
    kLog.warn(
        "parse error in {} at line {}, column {}: {}", m_path.string(), src.begin.line, src.begin.column,
        e.description()
    );
    m_state = toml::table{};
  }
}

std::optional<bool> StateStore::boolValue(std::string_view owner, std::string_view key) const {
  if (!validStateIdentifier(owner) || !validStateIdentifier(key)) {
    kLog.warn("invalid state key {}.{}", owner, key);
    return std::nullopt;
  }

  const auto* table = m_state[owner].as_table();
  if (table == nullptr) {
    if (m_state.contains(owner)) {
      kLog.warn("state owner {} is not a table", owner);
    }
    return std::nullopt;
  }

  const auto* node = table->get(key);
  if (node == nullptr) {
    return std::nullopt;
  }
  if (auto value = node->value<bool>()) {
    return value;
  }

  kLog.warn("state value {}.{} is not a bool", owner, key);
  return std::nullopt;
}

std::optional<std::string> StateStore::stringValue(std::string_view owner, std::string_view key) const {
  if (!validStateIdentifier(owner) || !validStateIdentifier(key)) {
    kLog.warn("invalid state key {}.{}", owner, key);
    return std::nullopt;
  }

  const auto* table = m_state[owner].as_table();
  if (table == nullptr) {
    if (m_state.contains(owner)) {
      kLog.warn("state owner {} is not a table", owner);
    }
    return std::nullopt;
  }

  const auto* node = table->get(key);
  if (node == nullptr) {
    return std::nullopt;
  }
  if (auto value = node->value<std::string>()) {
    return value;
  }

  kLog.warn("state value {}.{} is not a string", owner, key);
  return std::nullopt;
}

bool StateStore::ownerValid(std::string_view owner) const {
  return validStateIdentifier(owner) && (!m_state.contains(owner) || m_state[owner].is_table());
}

bool StateStore::contains(std::string_view owner, std::string_view key) const {
  const auto* table = m_state[owner].as_table();
  return validStateIdentifier(owner) && validStateIdentifier(key) && table != nullptr && table->contains(key);
}

std::optional<std::vector<std::string>>
StateStore::stringArrayValue(std::string_view owner, std::string_view key) const {
  if (!validStateIdentifier(owner) || !validStateIdentifier(key)) {
    kLog.warn("invalid state key {}.{}", owner, key);
    return std::nullopt;
  }
  if (!contains(owner, key)) {
    return std::nullopt;
  }
  const auto* array = m_state[owner][key].as_array();
  if (array != nullptr) {
    std::vector<std::string> values;
    values.reserve(array->size());
    for (const auto& item : *array) {
      auto value = item.value<std::string>();
      if (!value.has_value()) {
        kLog.warn("state value {}.{} is not a string array", owner, key);
        return std::nullopt;
      }
      values.push_back(std::move(*value));
    }
    return values;
  }
  kLog.warn("state value {}.{} is not a string array", owner, key);
  return std::nullopt;
}

bool StateStore::setStringArray(std::string_view owner, std::string_view key, const std::vector<std::string>& value) {
  if (m_path.empty() || !validStateIdentifier(owner) || !validStateIdentifier(key)) {
    return false;
  }
  auto previous = m_state;
  auto* table = ensureTable(m_state, owner);
  toml::array array;
  for (const auto& item : value) {
    array.push_back(item);
  }
  table->insert_or_assign(key, std::move(array));
  if (!write()) {
    m_state = std::move(previous);
    return false;
  }
  return true;
}

bool StateStore::setBool(std::string_view owner, std::string_view key, bool value) {
  if (m_path.empty()) {
    return false;
  }
  if (!validStateIdentifier(owner) || !validStateIdentifier(key)) {
    kLog.warn("invalid state key {}.{}", owner, key);
    return false;
  }

  auto previous = m_state;
  auto* table = ensureTable(m_state, owner);
  if (table == nullptr) {
    return false;
  }

  if (auto existing = (*table)[key].value<bool>(); existing.has_value() && *existing == value) {
    return true;
  }

  table->insert_or_assign(key, value);
  if (!write()) {
    m_state = std::move(previous);
    kLog.warn("failed to write {}", m_path.string());
    return false;
  }

  return true;
}

bool StateStore::setString(std::string_view owner, std::string_view key, std::string_view value) {
  if (m_path.empty()) {
    return false;
  }
  if (!validStateIdentifier(owner) || !validStateIdentifier(key)) {
    kLog.warn("invalid state key {}.{}", owner, key);
    return false;
  }

  auto previous = m_state;
  auto* table = ensureTable(m_state, owner);
  if (table == nullptr) {
    return false;
  }

  if (auto existing = (*table)[key].value<std::string>(); existing.has_value() && *existing == value) {
    return true;
  }

  table->insert_or_assign(key, std::string(value));
  if (!write()) {
    m_state = std::move(previous);
    kLog.warn("failed to write {}", m_path.string());
    return false;
  }

  return true;
}

bool StateStore::clearOwner(std::string_view owner) {
  if (m_path.empty()) {
    return false;
  }
  if (!validStateIdentifier(owner)) {
    kLog.warn("invalid state owner {}", owner);
    return false;
  }
  if (!m_state.contains(owner)) {
    return true;
  }

  m_state.erase(owner);
  if (!write()) {
    kLog.warn("failed to write {}", m_path.string());
    return false;
  }

  return true;
}

const toml::table* StateStore::ownerTable(std::string_view owner) const {
  return validStateIdentifier(owner) ? m_state[owner].as_table() : nullptr;
}

bool StateStore::setOwnerTable(std::string_view owner, toml::table table) {
  if (m_path.empty() || !validStateIdentifier(owner)) {
    return false;
  }
  auto previous = m_state;
  m_state.insert_or_assign(owner, std::move(table));
  if (!write()) {
    m_state = std::move(previous);
    kLog.warn("failed to write {}", m_path.string());
    return false;
  }
  return true;
}

bool StateStore::write() {
  if (m_path.empty()) {
    return false;
  }
  if (!m_parseError.empty()) {
    if (!keepDamagedFile(m_path)) {
      return false;
    }
    m_parseError.clear();
  }

  andromeda::writeFileAsync(
      m_path, formatToml(m_state),
      [](const std::filesystem::path& path, const std::string& text) {
        return andromeda::writeFileReplacing(path, text, 0600);
      },
      m_saved
  );
  return true;
}
