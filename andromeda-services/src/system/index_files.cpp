#include "system/index_files.h"

#include "core/log.h"

#include <algorithm>
#include <charconv>
#include <string_view>
#include <utility>

namespace {
  constexpr Logger kLog("files");
  // A copy of many files gives one list for its burst, and a list that takes long is asked for less often.
  constexpr std::chrono::milliseconds kShortestRest{1000};
  constexpr int kRestPerList = 20;
  constexpr std::chrono::seconds kFirstRetry{5};
  constexpr std::chrono::seconds kLastRetry{120};

  template <typename T> bool number(std::string_view text, T& out) {
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), out);
    return error == std::errc{} && end == text.data() + text.size();
  }

  std::uint64_t mixed(std::uint64_t sum, std::uint64_t value) {
    return (sum ^ (value + 0x9e3779b97f4a7c15ULL + (sum << 6U) + (sum >> 2U))) * 0x100000001b3ULL;
  }
} // namespace

IndexFiles::IndexFiles(std::string kind, Changed changed) : m_kind(std::move(kind)), m_changed(std::move(changed)) {}

void IndexFiles::list() {
  m_waiting = false;
  m_page = {};
  m_begun = std::chrono::steady_clock::now();
  if (!m_client.every(m_kind, 0)) {
    lost();
  }
}

void IndexFiles::lost() {
  m_client.close();
  m_page = {};
  m_retry = std::clamp(m_retry * 2, kFirstRetry, kLastRetry);
  m_next.start(m_retry, [this] { list(); });
  if (!std::exchange(m_told, true)) {
    kLog.debug("no file index: {} files are not looked for", m_kind);
    m_changed({});
  }
}

void IndexFiles::doAddPollFds(std::vector<pollfd>& fds) {
  if (m_client.fd() >= 0) {
    fds.push_back({.fd = m_client.fd(), .events = m_client.pollEvents(), .revents = 0});
  }
}

void IndexFiles::dispatch(const std::vector<pollfd>& fds, std::size_t startIdx) {
  if (m_client.fd() < 0 || startIdx >= fds.size() || fds[startIdx].fd != m_client.fd()) {
    return;
  }
  std::vector<std::vector<std::string>> answers;
  const bool open = m_client.dispatch(fds[startIdx].revents, [&](std::vector<std::string> rows) { answers.push_back(std::move(rows)); });
  for (const auto& rows : answers) {
    answered(rows);
  }
  if (!open && !m_next.active()) {
    lost();
  }
}

void IndexFiles::answered(const std::vector<std::string>& rows) {
  constexpr std::string_view kAt = "at ";
  constexpr std::string_view kRoot = "root ";
  constexpr std::string_view kMore = "more ";
  std::uint64_t state = 0;
  if (rows.empty() || !rows.front().starts_with(kAt) || !number(std::string_view(rows.front()).substr(kAt.size()), state)) {
    lost(); // an index from before these requests: it runs until the next sign-in
    return;
  }
  m_retry = {};
  if (m_waiting) {
    m_next.start(m_rest, [this] { list(); });
    return;
  }
  if (m_page.roots.empty()) {
    m_state = state; // of the first page: what changed while the others came is told at once
  }
  std::int64_t more = 0;
  for (const std::string& row : rows) {
    if (row.starts_with(kRoot)) {
      m_page.roots.emplace_back(row.substr(kRoot.size()));
    } else if (row.starts_with(kMore)) {
      number(std::string_view(row).substr(kMore.size()), more);
    } else if (row.starts_with('/')) { // path, mtime, size, type, match
      const std::string_view all = row;
      const std::size_t path = all.find('\t');
      const std::size_t time = path != std::string_view::npos ? all.find('\t', path + 1) : path;
      const std::size_t size = time != std::string_view::npos ? all.find('\t', time + 1) : time;
      File file;
      if (size != std::string_view::npos && number(all.substr(path + 1, time - path - 1), file.mtimeNs)
          && number(all.substr(time + 1, size - time - 1), file.size)) {
        file.path = all.substr(0, path);
        m_page.files.push_back(std::move(file));
      }
    }
  }
  if (more != 0) {
    if (!m_client.every(m_kind, more)) {
      lost();
    }
    return;
  }
  const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - m_begun);
  m_rest = std::max(kShortestRest, took * kRestPerList);
  m_waiting = true;
  std::uint64_t sum = m_page.files.size();
  for (const auto& root : m_page.roots) {
    sum = mixed(sum, std::hash<std::string>{}(root.native()));
  }
  for (const File& file : m_page.files) {
    sum = mixed(mixed(sum, std::hash<std::string>{}(file.path.native())), static_cast<std::uint64_t>(file.mtimeNs ^ file.size));
  }
  if (!m_client.changes(m_kind, m_state)) {
    lost();
  }
  if (!std::exchange(m_told, true) || sum != m_sum) {
    m_sum = sum;
    kLog.debug("{} {} files on {} drives, found in {} ms", m_page.files.size(), m_kind, m_page.roots.size(), took.count());
    m_changed(std::exchange(m_page, {}));
  }
}
