#include "system/index_search.h"

#include "core/blocking_pool.h"
#include "core/deferred_call.h"
#include "core/files/file_info.h"
#include "core/log.h"

#include <algorithm>
#include <filesystem>
#include <iterator>
#include <optional>
#include <ranges>
#include <thread>
#include <utility>

namespace {

  constexpr Logger kLog("files");
  constexpr int kLimit = 200;
  constexpr std::chrono::milliseconds kSearchDebounce{60}; // typing faster than this sends one query

} // namespace

IndexSearch::~IndexSearch() { disconnect(); }

bool IndexSearch::available() {
  const std::string path = IndexClient::socketPath();
  std::error_code ec;
  return !path.empty() && std::filesystem::exists(path, ec);
}

void IndexSearch::disconnect() {
  m_client.close();
  m_asked.clear();
}

void IndexSearch::query(const std::string& text, std::string_view kind, Answer done) {
  send(text, kind, [done = std::move(done)](const std::string& resultText, Status, Rows rows) {
    done(resultText, std::move(rows));
  }, 0, {}, nullptr);
}

void IndexSearch::search(const std::string& text, std::string_view kind, Answer done) {
  searchWithStatus(text, kind, [done = std::move(done)](const std::string& resultText, Status, Rows rows) {
    done(resultText, std::move(rows));
  });
}

void IndexSearch::searchWithStatus(const std::string& text, std::string_view kind, DetailedAnswer done,
                                   const std::string& folder, const void* owner) {
  m_typed[owner].debounce.start(kSearchDebounce, [this, text, folder, owner, kind = std::string(kind), done = std::move(done)]() mutable {
    m_typed[owner].newest = ++m_searches;
    send(text, kind, std::move(done), m_searches, folder, owner);
  });
}

void IndexSearch::cancelSearch() {
  for (auto& [owner, typed] : m_typed) {
    typed.debounce.stop();
    typed.newest = ++m_searches;
  }
  armDeadline();
}

void IndexSearch::armDeadline() {
  std::optional<std::chrono::steady_clock::time_point> next;
  const auto consider = [this, &next](const Asked& asked) {
    if (!superseded(asked) && (!next || asked.due < *next)) {
      next = asked.due;
    }
  };
  std::ranges::for_each(m_statting | std::views::values, consider);
  std::ranges::for_each(m_asked, consider);
  if (!next) {
    m_deadline.stop();
    return;
  }
  const auto left = std::max(*next - std::chrono::steady_clock::now(), std::chrono::steady_clock::duration::zero());
  m_deadline.start(std::chrono::ceil<std::chrono::milliseconds>(left), [this] { expire(); });
}

void IndexSearch::expire() {
  std::vector<Asked> open;
  for (auto& [answer, asked] : m_statting) {
    open.push_back(std::move(asked));
  }
  std::ranges::move(m_asked, std::back_inserter(open));
  kLog.warn("andromeda-index did not answer in {} s", kAnswerDeadline.count());
  disconnect();
  m_statting.clear();
  m_statted.clear();
  m_delivered = m_answers;
  m_deadline.stop();
  const std::weak_ptr<bool> alive = m_alive;
  for (const Asked& asked : open) {
    if (alive.expired()) {
      return;
    }
    if (!superseded(asked)) {
      asked.done(asked.text, Status::Unavailable, {});
    }
  }
}

void IndexSearch::send(const std::string& text, std::string_view kind, DetailedAnswer done, std::uint64_t search,
                       const std::string& folder, const void* owner) {
  if (!folder.empty() && !IndexClient::validFolder(folder)) {
    armDeadline();
    done(text, Status::Unindexed, {});
    return;
  }
  const auto now = std::chrono::steady_clock::now();
  // Searches nobody waits for any more run no timer: a daemon silent on them is left here.
  if (!m_asked.empty() && m_asked.front().due <= now
      && std::ranges::all_of(m_asked, [this](const Asked& asked) { return superseded(asked); })) {
    disconnect();
  }
  if (!m_client.query(kLimit, text, kind, folder)) {
    kLog.debug("andromeda-index not reachable");
    for (Asked& asked : std::exchange(m_asked, {})) {
      answered(std::move(asked), {}, Status::Unavailable);
    }
    done(text, Status::Unavailable, {});
    return;
  }
  m_asked.push_back(
      {.text = text, .done = std::move(done), .search = search, .owner = owner, .due = now + kAnswerDeadline}
  );
  armDeadline();
}

void IndexSearch::doAddPollFds(std::vector<pollfd>& fds) {
  if (m_client.fd() >= 0) {
    fds.push_back({.fd = m_client.fd(), .events = m_client.pollEvents(), .revents = 0});
  }
}

void IndexSearch::dispatch(const std::vector<pollfd>& fds, std::size_t startIdx) {
  if (m_client.fd() < 0 || startIdx >= fds.size() || fds[startIdx].fd != m_client.fd()) {
    return;
  }
  const bool open = m_client.dispatch(fds[startIdx].revents, [this](std::vector<std::string> rows) {
    if (m_asked.empty()) {
      return;
    }
    Asked asked = std::move(m_asked.front());
    m_asked.pop_front();
    if (rows.size() == 1 && rows.front() == "unindexed") {
      answered(std::move(asked), {}, Status::Unindexed);
      return;
    }
    std::vector<Hit> hits;
    if (!superseded(asked)) {
      hits.reserve(rows.size());
      for (std::string& row : rows) { // "path\tmtime_ns\tsize\tkind\tmatch"
        const bool text = row.ends_with("\tc");
        row.resize(std::min(row.find('\t'), row.size()));
        hits.push_back({.path = std::move(row), .text = text});
      }
    }
    answered(std::move(asked), std::move(hits));
  });
  if (!open) {
    for (Asked& asked : std::exchange(m_asked, {})) {
      answered(std::move(asked), {}, Status::Unavailable);
    }
  }
}

void IndexSearch::answered(Asked asked, std::vector<Hit> hits, Status status) {
  asked.status = status;
  const std::uint64_t answer = m_answers++;
  const bool stat = !superseded(asked) && !hits.empty();
  m_statting.emplace(answer, std::move(asked));
  if (!stat) {
    deliver(answer, {});
    return;
  }
  std::vector<std::filesystem::path> paths;
  paths.reserve(hits.size());
  for (const Hit& hit : hits) {
    paths.emplace_back(hit.path);
  }
  BlockingPool::instance().run(paths, [this, alive = std::weak_ptr<bool>(m_alive), answer, hits = std::move(hits)] {
    Rows rows;
    for (const auto& [path, text] : hits) {
      if (auto info = statFile(std::filesystem::path(path))) {
        info->setNameKeepLabel(path);
        info->textMatch = text;
        rows.push_back(std::make_shared<const FileInfo>(std::move(*info)));
      }
    }
    DeferredCall::callLater([this, alive, answer, rows = std::move(rows)]() mutable {
      if (!alive.expired()) {
        deliver(answer, std::move(rows));
      }
    });
  });
}

void IndexSearch::deliver(std::uint64_t answer, Rows rows) {
  if (answer < m_delivered) return; // a retired stat may finish after a retry
  m_statted.emplace(answer, std::move(rows));
  for (auto it = m_statted.find(m_delivered); it != m_statted.end(); it = m_statted.find(m_delivered)) {
    Rows ready = std::move(it->second);
    m_statted.erase(it);
    auto node = m_statting.extract(m_delivered);
    ++m_delivered;
    armDeadline();
    if (!superseded(node.mapped())) {
      node.mapped().done(node.mapped().text, node.mapped().status, std::move(ready));
    }
  }
}
