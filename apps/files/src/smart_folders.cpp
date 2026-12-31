#include "smart_folders.h"

#include "core/blocking_pool.h"
#include "i18n/i18n.h"
#include "protocols/xdg_dirs.h"
#include "state_file.h"
#include "core/deferred_call.h"
#include "core/files/file_info.h"
#include "system/index_search.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <format>
#include <iterator>
#include <sstream>
#include <thread>

#include <nlohmann/json.hpp>

namespace fs = std::filesystem;

namespace {
  std::string lower(std::string s) {
    std::ranges::transform(s, s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
  }

  // The index kind words, matched on the content type the name gives (the browser's kind chips do the same).
  bool kindMatches(const FileInfo& info, const std::string& kind) {
    const std::string_view t = info.contentType;
    const auto has = [&](std::string_view part) { return t.find(part) != std::string_view::npos; };
    if (kind.empty()) {
      return true;
    }
    if (info.isDir) {
      return false;
    }
    if (kind == "pdf") {
      return t == "application/pdf";
    }
    if (kind == "image") {
      return t.starts_with("image/");
    }
    if (kind == "doc") {
      return (t.starts_with("text/") && t != "text/csv") || has("msword") || has("wordprocessing") ||
             has("opendocument.text") || t == "application/rtf";
    }
    if (kind == "sheet") {
      return t == "text/csv" || has("spreadsheet") || has("ms-excel");
    }
    return true;
  }

  std::int64_t cutoffNs(int days) {
    if (days <= 0) {
      return 0;
    }
    const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                         std::chrono::system_clock::now().time_since_epoch()).count();
    return now - std::int64_t{days} * 24 * 3600 * 1'000'000'000;
  }

  // The index's word rule: one word is in the name, each other one in the name or in a folder between it and the root.
  bool textMatches(const std::vector<std::string>& words, const fs::path& path, const fs::path& root) {
    const auto in = [](const std::string& text) {
      return [&text](const std::string& word) { return text.find(word) != std::string::npos; };
    };
    if (words.empty()) {
      return true;
    }
    const std::string name = lower(path.filename().string());
    if (std::ranges::none_of(words, in(name))) {
      return false;
    }
    const std::string below = lower(path.string().substr(root.string().size()));
    return std::ranges::all_of(words, in(below));
  }

  std::vector<std::string> wordsOf(const std::string& text) {
    std::istringstream in(lower(text));
    return {std::istream_iterator<std::string>(in), {}};
  }

  void finish(smart_folders::Rows& rows) {
    std::ranges::sort(rows, [](const auto& a, const auto& b) { return a->mtimeNs > b->mtimeNs; });
    if (rows.size() > smart_folders::kMaxRows) {
      rows.resize(smart_folders::kMaxRows);
    }
  }

  std::string kindLabel(const std::string& kind) {
    return kind == "pdf"     ? i18n::tr("files.smart.kind-pdf")
           : kind == "image" ? i18n::tr("files.smart.kind-image")
           : kind == "doc"   ? i18n::tr("files.smart.kind-doc")
           : kind == "sheet" ? i18n::tr("files.smart.kind-sheet")
                             : std::string();
  }

  // The saved searches of a smart-folders.json list; false when a part of it is not taken.
  bool parseFolders(const nlohmann::json& list, std::vector<SmartFolder>& out) {
    if (!list.is_array()) {
      return false;
    }
    bool whole = true;
    for (const auto& j : list) {
      try {
        SmartFolder folder{.name = j.value("name", ""), .text = j.value("text", ""), .kind = j.value("kind", ""),
                           .days = j.value("days", 0), .folder = fs::path(j.value("folder", "")),
                           .unknown = unknownKeys(j, {"name", "text", "kind", "days", "folder"})};
        if (folder.name.empty()) {
          whole = false;
          continue;
        }
        out.push_back(std::move(folder));
      } catch (const nlohmann::json::exception&) {
        whole = false;
      }
    }
    return whole;
  }
} // namespace

std::string SmartFolder::sentence() const {
  std::vector<std::string> parts;
  if (!text.empty()) {
    parts.push_back(i18n::tr("files.smart.sentence-name", "text", text));
  }
  if (!kind.empty()) {
    parts.push_back(i18n::tr("files.smart.sentence-kind", "kind", kindLabel(kind)));
  }
  if (days == 1) {
    parts.push_back(i18n::tr("files.smart.sentence-today"));
  } else if (days > 0) {
    parts.push_back(days == 365 ? i18n::tr("files.smart.sentence-year")
                                : i18n::tr("files.smart.sentence-days", "days", days));
  }
  parts.push_back(folder.empty() ? i18n::tr("files.smart.sentence-pc") : i18n::tr("files.smart.sentence-folder", "name", folder.filename().string()));
  std::string out;
  for (const auto& p : parts) {
    out += (out.empty() ? "" : " · ") + p;
  }
  return out;
}

namespace smart_folders {

  fs::path configPath() {
    return fs::path(xdg::configHome()) / "andromeda" / "files" / "smart-folders.json";
  }

  std::vector<SmartFolder> load() {
    std::vector<SmartFolder> out;
    if (const auto text = readStateFile(configPath())) {
      parseFolders(nlohmann::json::parse(*text, nullptr, false), out);
    }
    return out;
  }

  void save(const std::vector<SmartFolder>& folders) {
    nlohmann::json doc = nlohmann::json::array();
    for (const auto& f : folders) {
      doc.push_back(withKeys(
          f.unknown,
          {{"name", f.name}, {"text", f.text}, {"kind", f.kind}, {"days", f.days}, {"folder", f.folder.string()}}
      ));
    }
    saveStateJson(configPath(), doc, 2, [](const nlohmann::json& old) {
      std::vector<SmartFolder> taken;
      return parseFolders(old, taken);
    });
  }

  void run(const SmartFolder& folder, IndexSearch* index, std::weak_ptr<bool> alive, std::function<void(Rows)> done) {
    // The index answers with its 200 best rows; the walk lists all of a folder's.
    if (!folder.folder.empty() || index == nullptr || !IndexSearch::available()) {
      walk(folder, std::move(alive), std::move(done));
      return;
    }
    index->query(folder.text, folder.kind, [cutoff = cutoffNs(folder.days), alive, done](const std::string&, Rows rows) {
      if (alive.expired()) {
        return;
      }
      std::erase_if(rows, [&](const auto& r) { return r->mtimeNs < cutoff; });
      finish(rows);
      done(std::move(rows));
    });
  }

  void walk(const SmartFolder& folder, std::weak_ptr<bool> alive, std::function<void(Rows)> done) {
    const std::int64_t cutoff = cutoffNs(folder.days);
    const char* home = std::getenv("HOME");
    const fs::path root = folder.folder.empty() ? fs::path(home != nullptr ? home : "/") : folder.folder;
    BlockingPool::instance().run(root, [folder, root, cutoff, alive, done = std::move(done)] {
      Rows rows;
      std::error_code ec;
      std::size_t seen = 0;
      const std::vector<std::string> words = wordsOf(folder.text);
      fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec);
      for (const fs::recursive_directory_iterator end; !ec && it != end && seen < kWalkLimit; it.increment(ec), ++seen) {
        if (alive.expired()) {
          return;
        }
        const std::string name = it->path().filename().string();
        std::error_code typeEc;
        if (name.starts_with('.')) {
          if (it->is_directory(typeEc)) {
            it.disable_recursion_pending();
          }
          continue;
        }
        if (!textMatches(words, it->path(), root)) {
          continue;
        }
        auto info = statFile(it->path());
        if (info && kindMatches(*info, folder.kind) && info->mtimeNs >= cutoff) {
          info->setNameKeepLabel(it->path().string());
          rows.push_back(std::make_shared<const FileInfo>(std::move(*info)));
        }
      }
      finish(rows);
      DeferredCall::callLater([alive, done, rows = std::move(rows)]() mutable {
        if (!alive.expired()) {
          done(std::move(rows));
        }
      });
    });
  }

} // namespace smart_folders
