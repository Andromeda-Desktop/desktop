#include "i18n_catalog.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <fstream>
#include <functional>
#include <nlohmann/json.hpp>
#include <system_error>

namespace i18n {

  namespace {
    using Lengths = std::array<std::uint32_t, 2>;

    std::uint32_t hashOf(std::string_view key) {
      return static_cast<std::uint32_t>(std::hash<std::string_view>{}(key));
    }

    void flatten(const nlohmann::json& node, const std::string& prefix, std::vector<Catalog::Entry>& out) {
      for (auto it = node.begin(); it != node.end(); ++it) {
        std::string path = prefix.empty() ? it.key() : prefix + "." + it.key();
        if (it->is_object()) {
          flatten(*it, path, out);
        } else if (it->is_string()) {
          out.emplace_back(std::move(path), it->get<std::string>());
        }
      }
    }
  } // namespace

  Catalog::View Catalog::read(Slot slot) const {
    Lengths lengths{};
    std::memcpy(lengths.data(), m_texts.data() + slot.at, sizeof(lengths));
    const std::string_view texts(m_texts.data(), m_texts.size());
    const std::size_t key = slot.at + sizeof(lengths);
    return {.key = texts.substr(key, lengths[0]), .text = texts.substr(key + lengths[0], lengths[1])};
  }

  std::optional<std::string_view> Catalog::find(std::string_view key) const {
    const auto same = std::ranges::equal_range(m_slots, hashOf(key), {}, &Slot::hash);
    for (const Slot slot : same) {
      if (const View entry = read(slot); entry.key == key) {
        return entry.text;
      }
    }
    return std::nullopt;
  }

  std::optional<std::string_view> Catalog::keyOf(std::string_view text) const {
    for (const Slot slot : m_slots) {
      if (const View entry = read(slot); entry.text == text) {
        return entry.key;
      }
    }
    return std::nullopt;
  }

  void Catalog::merge(const std::vector<Entry>& entries) {
    std::size_t bytes = m_texts.size();
    for (const auto& [key, text] : entries) {
      bytes += sizeof(Lengths) + key.size() + text.size();
    }
    m_texts.reserve(bytes);
    m_slots.reserve(m_slots.size() + entries.size());
    for (const auto& [key, text] : entries) {
      m_slots.push_back({.hash = hashOf(key), .at = static_cast<std::uint32_t>(m_texts.size())});
      const auto lengths = std::bit_cast<std::array<char, sizeof(Lengths)>>(
          Lengths{static_cast<std::uint32_t>(key.size()), static_cast<std::uint32_t>(text.size())}
      );
      m_texts.insert(m_texts.end(), lengths.begin(), lengths.end());
      m_texts.insert(m_texts.end(), key.begin(), key.end());
      m_texts.insert(m_texts.end(), text.begin(), text.end());
    }
    // The latest entry comes first among equals, so it is the one that find() and unique() keep.
    std::ranges::sort(m_slots, [this](Slot a, Slot b) {
      if (a.hash != b.hash) {
        return a.hash < b.hash;
      }
      const std::string_view keyA = read(a).key;
      const std::string_view keyB = read(b).key;
      return keyA != keyB ? keyA < keyB : a.at > b.at;
    });
    const auto replaced = std::ranges::unique(m_slots, [this](Slot a, Slot b) {
      return a.hash == b.hash && read(a).key == read(b).key;
    });
    m_slots.erase(replaced.begin(), replaced.end());
  }

  void Catalog::clear() {
    m_slots = {};
    m_texts = {};
  }

  CatalogRead readCatalogFile(const std::filesystem::path& path, Catalog& out, std::string_view prefix,
                              std::string* error) {
    std::ifstream file(path);
    if (!file.is_open()) {
      return CatalogRead::Missing;
    }
    try {
      const auto json = nlohmann::json::parse(file);
      if (!json.is_object()) {
        if (error != nullptr) {
          *error = "not a JSON object";
        }
        return CatalogRead::Invalid;
      }
      std::vector<Catalog::Entry> entries;
      flatten(json, std::string(prefix), entries);
      out.merge(entries);
      return CatalogRead::Ok;
    } catch (const std::exception& e) {
      if (error != nullptr) {
        *error = e.what();
      }
      return CatalogRead::Invalid;
    }
  }

  std::filesystem::path catalogDir(const std::filesystem::path& sourceDir, const std::filesystem::path& installedDir) {
    std::error_code ec;
    return std::filesystem::exists(sourceDir / "en.json", ec) ? sourceDir : installedDir;
  }

  namespace detail {
    // Linear search over args: they almost always hold 3 entries or fewer.
    std::string interpolate(std::string_view tmpl, std::span<const Pair> args) {
      std::string out;
      out.reserve(tmpl.size());
      const std::size_t n = tmpl.size();
      std::size_t i = 0;
      while (i < n) {
        const char c = tmpl[i];
        if (c != '{') {
          out.push_back(c);
          ++i;
          continue;
        }
        const std::size_t end = tmpl.find('}', i + 1);
        if (end == std::string_view::npos) {
          out.append(tmpl.substr(i));
          break;
        }
        const std::string_view name = tmpl.substr(i + 1, end - i - 1);
        bool matched = false;
        for (const auto& p : args) {
          if (p.first == name) {
            out.append(p.second);
            matched = true;
            break;
          }
        }
        if (!matched) {
          out.append(tmpl.substr(i, end - i + 1));
        }
        i = end + 1;
      }
      return out;
    }
  } // namespace detail

} // namespace i18n
