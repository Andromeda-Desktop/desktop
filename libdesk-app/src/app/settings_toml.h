#pragma once

// The TOML side of a SettingsFile schema whose bad values fall back key by key. Include it from that schema's .cpp only.

#include "app/settings_file.h"
#include "core/log.h"

#define TOML_HEADER_ONLY 1
#define TOML_EXCEPTIONS 0
#include "protocols/toml.h"

#include <array>
#include <cstdint>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

namespace settings_toml {

  inline std::variant<toml::table, SettingsFileError> parse(std::string_view text) {
    toml::parse_result parsed = toml::parse(text);
    if (!parsed) {
      const toml::parse_error& e = parsed.error();
      return SettingsFileError{std::string(e.description()), static_cast<int>(e.source().begin.line)};
    }
    return std::move(parsed).table();
  }

  // Each read leaves `out` as it is for an absent key, and warns for a value it cannot take.
  class Reader {
  public:
    explicit Reader(const toml::table& root) : m_root(root) {}

    void boolean(std::string_view table, std::string_view key, bool& out) const {
      if (const toml::node* n = find(table, key)) {
        if (const auto v = n->value_exact<bool>()) {
          out = *v;
        } else {
          reject(*n, table, key, "true or false");
        }
      }
    }

    void integer(std::string_view table, std::string_view key, int min, int max, int& out) const {
      if (const toml::node* n = find(table, key)) {
        const auto v = n->value_exact<std::int64_t>();
        if (v && *v >= min && *v <= max) {
          out = static_cast<int>(*v);
        } else {
          reject(*n, table, key, "a whole number from " + std::to_string(min) + " to " + std::to_string(max));
        }
      }
    }

    // `names` are in the order of the enum's values.
    template <typename E, std::size_t N>
    void choice(std::string_view table, std::string_view key, const std::array<std::string_view, N>& names,
                E& out) const {
      if (const toml::node* n = find(table, key)) {
        if (const auto v = n->value_exact<std::string>()) {
          for (std::size_t i = 0; i < N; ++i) {
            if (names[i] == *v) {
              out = static_cast<E>(i);
              return;
            }
          }
        }
        std::string list;
        for (const std::string_view name : names) {
          list += (list.empty() ? "\"" : ", \"") + std::string(name) + "\"";
        }
        reject(*n, table, key, "one of " + list);
      }
    }

  private:
    static constexpr Logger kLog{"settings"};

    [[nodiscard]] const toml::node* find(std::string_view table, std::string_view key) const {
      const toml::node* t = m_root.get(table);
      if (t == nullptr) {
        return nullptr;
      }
      if (!t->is_table()) {
        kLog.warn("line {}: [{}] must be a table", t->source().begin.line, table);
        return nullptr;
      }
      return t->as_table()->get(key);
    }

    static void reject(const toml::node& node, std::string_view table, std::string_view key, std::string_view wanted) {
      kLog.warn("line {}: {}.{} must be {}; using the default", node.source().begin.line, table, key, wanted);
    }

    const toml::table& m_root;
  };

  // The tables of `previous`, empty when it does not parse.
  inline toml::table tablesOf(std::string_view previous) {
    toml::parse_result parsed = toml::parse(previous);
    return parsed ? std::move(parsed).table() : toml::table{};
  }

  inline toml::table& tableIn(toml::table& root, std::string_view name) {
    toml::node* t = root.get(name);
    if (t == nullptr || !t->is_table()) {
      root.insert_or_assign(name, toml::table{});
      t = root.get(name);
    }
    return *t->as_table();
  }

  // The file text: `comment` as its first line, then the tables.
  inline std::string document(std::string_view comment, const toml::table& root) {
    std::ostringstream out;
    out << "# " << comment << '\n' << root << '\n';
    return out.str();
  }

} // namespace settings_toml
