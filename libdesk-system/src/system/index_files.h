#pragma once

#include "core/poll_source.h"
#include "core/timer_manager.h"
#include "system/index_client.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

// All files of one kind that are the user's own, wherever they are on this computer and the drives in it: what an app
// shows of music, videos or photos without being told where to look. They come from the file index (requests `every` and
// `changes` in indexer/src/query_server.h), so nothing reads the disk a second time. Not in it: hidden files, the trash,
// what belongs to a program, a game or a project, network drives and private folders.
class IndexFiles final : public PollSource {
public:
  struct File {
    std::filesystem::path path;
    std::int64_t mtimeNs = 0;
    std::int64_t size = 0;
  };
  struct Found {
    std::vector<File> files;
    std::vector<std::filesystem::path> roots; // the home folder, then the drives; empty without an index
  };
  // Runs once after start(), or inside it and empty when there is no index, and then whenever the files are others. While the index
  // is built for the first time nothing comes until it is there. When the index goes away the last files stand.
  using Changed = std::function<void(Found found)>;

  // `kind`: audio, video or image, as the kind: words of a search.
  IndexFiles(std::string kind, Changed changed);

  void start() { list(); }

  void dispatch(const std::vector<pollfd>& fds, std::size_t startIdx) override;

protected:
  void doAddPollFds(std::vector<pollfd>& fds) override;

private:
  void list();
  void answered(const std::vector<std::string>& rows);
  void lost();

  std::string m_kind;
  Changed m_changed;
  IndexClient m_client;
  Timer m_next; // the next list, or the next try to reach the index
  bool m_waiting = false; // for changes; else for a page
  bool m_told = false;
  Found m_page; // what came of the list so far
  std::uint64_t m_state = 0; // the number of the list being read
  std::uint64_t m_sum = 0;   // of the files last told
  std::chrono::steady_clock::time_point m_begun;
  std::chrono::milliseconds m_rest{0}; // between word of a change and the next list
  std::chrono::seconds m_retry{0};
};
