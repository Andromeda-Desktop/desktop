#include "calculator_history.h"

#include <nlohmann/json.hpp>

#include <chrono>

namespace {
  constexpr std::size_t kMaxEntries = 1000;
  constexpr std::size_t kMaxResult = 65536;
  constexpr std::uintmax_t kMaxFile = 96 * 1024 * 1024;
  using Entry = CalculatorHistory::Entry;
  using Entries = CalculatorHistory::Entries;
  using Json = nlohmann::json;

  Json encode(const Entry& entry) {
    return {
        {"id", entry.id}, {"time", entry.timestamp}, {"expression", entry.settings.expression},
        {"locale", entry.settings.locale}, {"angle", entry.settings.angle}, {"radix", entry.settings.radix},
        {"word", entry.settings.wordSize}, {"signed", entry.settings.signedWord},
        {"integer", entry.settings.integerContext}, {"value", entry.value}, {"pinned", entry.pinned}
    };
  }

  struct Loaded {
    Entries entries;
    std::uint64_t last = 0;
    bool whole = true;
  };

  Loaded decode(const Json& json) {
    if (!json.is_array()) {
      throw std::invalid_argument("history is not a list");
    }
    Loaded loaded;
    for (const auto& v : json) {
      Entry entry;
      try {
        entry.id = v.at("id").get<std::uint64_t>();
        entry.timestamp = v.at("time").get<std::int64_t>();
        entry.settings.expression = v.at("expression").get<std::string>();
        entry.settings.locale = v.at("locale").get<std::string>();
        entry.settings.angle = v.at("angle").get<desk_calc::Angle>();
        entry.settings.radix = v.at("radix").get<std::uint8_t>();
        entry.settings.wordSize = v.at("word").get<std::uint8_t>();
        entry.settings.signedWord = v.at("signed").get<bool>();
        entry.settings.integerContext = v.at("integer").get<bool>();
        entry.value = v.at("value").get<std::string>();
        entry.pinned = v.at("pinned").get<bool>();
      } catch (const Json::exception&) {
        loaded.whole = false;
        continue;
      }
      if (entry.id <= loaded.last || entry.settings.expression.size() > 4096 || entry.value.size() > kMaxResult) {
        loaded.whole = false;
        continue;
      }
      loaded.last = entry.id;
      loaded.entries.push_back(std::make_shared<Entry>(std::move(entry)));
      if (loaded.entries.size() > kMaxEntries) {
        loaded.entries.pop_front();
      }
    }
    return loaded;
  }
} // namespace

CalculatorHistory::CalculatorHistory(std::filesystem::path file) : m_file(std::move(file)) {}
CalculatorHistory::~CalculatorHistory() { flush(); }

void CalculatorHistory::load() {
  auto snapshot = std::make_shared<Loaded>();
  andromeda::runFileOpAsync([file = m_file, snapshot] {
    if (const auto text = file.read(kMaxFile)) {
      try {
        *snapshot = decode(Json::parse(*text));
        if (!snapshot->whole) {
          file.damaged("some entries cannot be read");
        }
      } catch (const std::exception& e) {
        file.damaged(e.what());
      }
    }
    return !file.unreadable();
  }, [this, alive = std::weak_ptr<int>(m_alive), snapshot](bool ok) {
    if (alive.expired()) {
      return;
    }
    Entries early = std::move(m_entries);
    m_entries = std::move(snapshot->entries);
    m_next = snapshot->last;
    for (const auto& row : early) {
      auto entry = std::make_shared<Entry>(*row);
      entry->id = ++m_next;
      m_entries.push_back(std::move(entry));
      if (m_entries.size() > kMaxEntries) {
        m_entries.pop_front();
      }
    }
    m_ready = true;
    m_canWrite = ok;
    scheduleWrite(false);
    if (m_change) {
      m_change();
    }
  });
}

void CalculatorHistory::append(desk_calc::Request settings, std::string value) {
  if (value.empty() || value.size() > kMaxResult) {
    return;
  }
  m_entries.push_back(std::make_shared<Entry>(Entry{.id = ++m_next,
      .timestamp = std::chrono::duration_cast<std::chrono::seconds>(
          std::chrono::system_clock::now().time_since_epoch()).count(),
      .settings = std::move(settings), .value = std::move(value)}));
  if (m_entries.size() > kMaxEntries) {
    m_entries.pop_front();
  }
  changed();
}

void CalculatorHistory::setPinned(std::uint64_t id, bool pinned) {
  for (auto& row : m_entries) {
    if (row->id == id && row->pinned != pinned) {
      auto entry = std::make_shared<Entry>(*row);
      entry->pinned = pinned;
      row = std::move(entry);
      changed();
      break;
    }
  }
}

void CalculatorHistory::clear() {
  if (!m_ready) {
    return;
  }
  // Written even when empty: a damaged file holds old entries that were not read.
  m_entries.clear();
  m_file.removeCopies();
  changed();
}

void CalculatorHistory::flush() { scheduleWrite(true); }

void CalculatorHistory::changed() {
  m_dirty = true;
  scheduleWrite(false);
  if (m_change) {
    m_change();
  }
}

void CalculatorHistory::scheduleWrite(bool force) {
  if (!m_dirty || !m_ready || !m_canWrite || (m_writing && !force)) {
    return;
  }
  m_dirty = false;
  m_writing = true;
  andromeda::runFileOpAsync([file = m_file, snapshot = m_entries] {
    try {
      Json json = Json::array();
      for (const auto& entry : snapshot) {
        json.push_back(encode(*entry));
      }
      return file.write(json.dump(), {.fileMode = 0600, .dirMode = 0700, .synced = true});
    } catch (const std::exception&) {
      return false;
    }
  }, [this, alive = std::weak_ptr<int>(m_alive)](bool ok) {
    if (alive.expired()) {
      return;
    }
    m_writing = false;
    if (!ok) {
      m_dirty = true;
    } else {
      scheduleWrite(false);
    }
  });
}
