#include "shell/shelf/listing.h"
#include "core/files/file_info.h"
#include "core/files/media_info.h"
#include "i18n/i18n.h"
#include "launcher/files_provider.h"
#include "system/index_client.h"
#include "util/file_utils.h"
#include "util/string_utils.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <ctime>
#include <glib.h>
#include <poll.h>

namespace shelf {
  namespace fs = std::filesystem;
  namespace {
    using Entries = std::vector<FilesProvider::RecentEntry>;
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

  Listing list(Tab tab, const std::string& screenshots, const std::string& needle, bool expanded) {
    Listing out;
    Entries rows;
    const std::size_t cap = expanded && tab == Tab::Recent ? kExpandedRecents : kResults;
    const auto search = StringUtils::toLower(needle);
    const auto matches = [&](const fs::path& path) {
      return search.empty() || StringUtils::toLower(path.filename().string()).contains(search);
    };
    std::error_code ec;
    if (tab == Tab::Recent) {
      const auto recent = FilesProvider::recentEntries();
      for (const auto& entry : *recent) {
        if (validPath(entry.second) && matches(entry.second) && fs::is_regular_file(entry.second, ec)) rows.push_back(entry);
        if (rows.size() == cap) break;
      }
    } else {
      const auto dir = folder(tab, screenshots);
      if (!validPath(dir)) return out;
      if (!search.empty() || !indexed(dir, rows)) {
        int scanned = 0;
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
          if (++scanned > kScan) { out.limited = true; break; }
          const auto& path = it->path();
          if (path.filename().native().starts_with('.') || !matches(path) || !it->is_regular_file(ec)) continue;
          const auto time = it->last_write_time(ec);
          if (!ec) rows.emplace_back(std::chrono::system_clock::to_time_t(fs::file_time_type::clock::to_sys(time)), path.string());
        }
        std::ranges::partial_sort(rows, rows.begin() + std::min<std::size_t>(rows.size(), kResults), std::greater<>{});
      }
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
