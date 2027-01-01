#pragma once

#include "calculator/calculation.h"
#include "protocols/async_file_writer.h"

#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <vector>

class CalculatorHistory {
public:
  struct Entry {
    std::uint64_t id = 0;
    std::int64_t timestamp = 0;
    desk_calc::Request settings;
    std::string value;
    bool pinned = false;
  };
  using Entries = std::deque<std::shared_ptr<const Entry>>;

  explicit CalculatorHistory(std::filesystem::path file);
  ~CalculatorHistory();

  void load();
  void append(desk_calc::Request settings, std::string value);
  void setPinned(std::uint64_t id, bool pinned);
  void clear();
  void flush();
  void onChanged(std::function<void()> callback) { m_change = std::move(callback); }

  [[nodiscard]] const Entries& entries() const { return m_entries; }
  [[nodiscard]] bool writable() const { return m_ready && m_canWrite; }

private:
  void changed();
  void scheduleWrite(bool force);

  andromeda::StateFile m_file;
  Entries m_entries;
  std::uint64_t m_next = 0;
  std::function<void()> m_change;
  bool m_ready = false;
  bool m_canWrite = false;
  bool m_dirty = false;
  bool m_writing = false;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
