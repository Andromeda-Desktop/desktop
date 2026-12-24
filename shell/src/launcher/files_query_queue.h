#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <utility>

// One untagged FIFO wire request, plus the newest ready request. A generation
// tracks desire, not text equality, so reset or A -> B -> A cannot reuse A's reply.
class FilesQueryQueue {
public:
  using Key = std::pair<std::string, std::optional<std::string>>;
  struct Query {
    Key key;
    int limit;
    std::string kind;
    std::uint64_t generation;
  };

  Query begin(Key key, int limit, std::string kind) {
    cancelDesired();
    m_desired = ++m_generation;
    return {std::move(key), limit, std::move(kind), *m_desired};
  }
  void cancelDesired() {
    m_desired.reset();
    m_ready.reset();
  }
  bool current(const Query& query) const { return m_desired == query.generation; }
  void ready(Query query) {
    if (current(query)) {
      m_ready = std::move(query);
    }
  }
  std::optional<Query> take() {
    if (m_active || !m_ready) {
      return std::nullopt;
    }
    m_active = std::exchange(m_ready, std::nullopt);
    return m_active;
  }
  std::optional<std::uint64_t> activeGeneration() const {
    return m_active ? std::optional(m_active->generation) : std::nullopt;
  }
  std::optional<Query> finish() { return std::exchange(m_active, std::nullopt); }
  void clear() {
    cancelDesired();
    m_active.reset();
  }

private:
  std::uint64_t m_generation = 0;
  std::optional<std::uint64_t> m_desired;
  std::optional<Query> m_active;
  std::optional<Query> m_ready;
};
