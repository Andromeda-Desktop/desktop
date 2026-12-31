#include "system/recording_folder.h"
#include "core/files/file_info.h"
#include "core/files/media_info.h"
#include "i18n/i18n.h"
#include "shelf/listing.h"
#include "system/index_client.h"
#include "system/recent_files.h"
#include "util/file_utils.h"
#include "util/string_utils.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <ctime>
#include <glib.h>
#include <poll.h>
#include <unordered_set>

namespace shelf {
  namespace fs = std::filesystem;
  namespace {
    using Entries = std::vector<recent_files::Entry>;
    constexpr int kResults = 100;
    constexpr int kScan = 20000;
    // Match Files' upper bound for the shared recent-files history.
    constexpr std::size_t kExpandedRecents = 200;

    bool indexed(const fs::path& dir, Entries& entries) {
      IndexClient client;
      if (!client.newestFiles(kResults, dir.string())) return false;
      bool done = false;
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
      while (!done && std::chrono::steady_clock::now() < deadline) {
        pollfd fd{client.fd(), client.pollEvents(), 0};
        if (::poll(&fd, 1, 250) <= 0) break;
        if (!client.dispatch(fd.revents, [&](const auto& rows) {
          done = true;
          for (const auto& row : rows) {
            const auto offset = row.find('\t');
            if (offset == row.npos || entries.size() >= kResults) continue;
            const auto path = row.substr(0, offset);
            std::error_code ec;
            if (!validPath(path) || fs::path(path).parent_path() != dir || !fs::is_regular_file(path, ec)) continue;
            Time stamp{};
            if (std::from_chars(row.data() + offset + 1, row.data() + row.size(), stamp).ec != std::errc{}) continue;
            entries.emplace_back(stamp / 1000000000, path);
          }
        })) break;
      }
      return !entries.empty();
    }

    // The newest files of a folder. Every file is looked at when the index has no answer or a name is searched.
    bool newest(const fs::path& dir, const std::string& search, const auto& matches, Entries& rows) {
      Entries found;
      std::error_code ec;
      bool limited = false;
      if (!validPath(dir)) return false;
      if (!search.empty() || !indexed(dir, found)) {
        int scanned = 0;
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
          if (++scanned > kScan) { limited = true; break; }
          const auto& path = it->path();
          if (path.filename().native().starts_with('.') || !matches(path) || !it->is_regular_file(ec)) continue;
          const auto time = it->last_write_time(ec);
          if (!ec) found.emplace_back(std::chrono::system_clock::to_time_t(fs::file_time_type::clock::to_sys(time)), path.string());
        }
        std::ranges::partial_sort(found, found.begin() + std::min<std::size_t>(found.size(), kResults), std::greater<>{});
        if (found.size() > kResults) found.resize(kResults);
      }
      rows.insert(rows.end(), std::make_move_iterator(found.begin()), std::make_move_iterator(found.end()));
      return limited;
    }

    bool sameDay(const std::tm& a, const std::tm& b) { return a.tm_year == b.tm_year && a.tm_yday == b.tm_yday; }
  }

  std::string dayLabel(Time time) {
    const auto now = std::time(nullptr);
    std::tm today{}, stamp{};
    localtime_r(&now, &today);
    localtime_r(&time, &stamp);
    if (sameDay(stamp, today)) return i18n::tr("shelf.day.today");
    --today.tm_mday;
    today.tm_isdst = -1;
    std::mktime(&today);
    if (sameDay(stamp, today)) return i18n::tr("shelf.day.yesterday");
    char label[80]{};
    std::strftime(label, sizeof(label), "%b %e, %Y", &stamp);
    return label;
  }

  fs::path folder(Tab tab, const std::string& screenshots) {
    if (tab == Tab::Screenshots) return screenshots.empty() ? FileUtils::defaultPicturesDirectory()
                                                           : FileUtils::expandUserPath(screenshots);
    if (tab == Tab::Downloads) {
      const auto* downloads = g_get_user_special_dir(G_USER_DIRECTORY_DOWNLOAD);
      if (downloads && *downloads) return downloads;
      return fs::path(g_get_home_dir()) / "Downloads";
    }
    return {};
  }

  std::vector<fs::path> readPaths(Tab tab, const std::string& screenshots) {
    if (tab != Tab::Recent) {
      return {folder(tab, screenshots)};
    }
    std::vector<fs::path> paths = recent_files::knownPaths();
    for (const auto& dir : {folder(Tab::Downloads, {}), folder(Tab::Screenshots, screenshots), recording::folder()}) {
      paths.push_back(dir);
    }
    return paths;
  }

  Listing list(Tab tab, const std::string& screenshots, const std::string& needle, bool expanded) {
    Listing out;
    Entries rows;
    const std::size_t cap = expanded && tab == Tab::Recent ? kExpandedRecents : kResults;
    const auto search = StringUtils::toLower(needle);
    const auto matches = [&](const fs::path& path) {
      return search.empty() || StringUtils::toLower(path.filename().string()).contains(search);
    };
    if (tab == Tab::Recent) {
      // Apps list what they opened. A new download, screenshot or recording is in no such list.
      std::error_code ec;
      const auto recent = recent_files::entries();
      for (const auto& entry : *recent) {
        if (validPath(entry.second) && matches(entry.second) && fs::is_regular_file(entry.second, ec)) rows.push_back(entry);
        if (rows.size() == cap) break;
      }
      for (const auto& dir : {folder(Tab::Downloads, {}), folder(Tab::Screenshots, screenshots), recording::folder()}) {
        out.limited |= newest(dir, search, matches, rows);
      }
      std::ranges::sort(rows, std::greater<>{});
      std::unordered_set<std::string> seen;
      std::erase_if(rows, [&](const auto& row) { return !seen.insert(row.second).second; });
    } else {
      out.limited |= newest(folder(tab, screenshots), search, matches, rows);
    }
    out.limited |= rows.size() >= cap;
    std::tm last{};
    for (const auto& [time, path] : rows) {
      if (out.paths.size() >= cap) break;
      std::tm stamp{};
      localtime_r(&time, &stamp);
      if (out.days.empty() || !sameDay(last, stamp)) {
        out.days.push_back(time);
        out.starts.push_back(out.paths.size());
        last = stamp;
      }
      out.paths.emplace_back(path);
      out.times.push_back(time);
      auto info = statFile(out.paths.back());
      out.infos.push_back(info ? std::make_shared<const FileInfo>(std::move(*info)) : nullptr);
    }
    if (tab == Tab::Screenshots && !out.paths.empty()) out.pixels = readImageSize(out.paths.front());
    return out;
  }
}
