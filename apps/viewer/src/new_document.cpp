#include "new_document.h"

#include "app/state_store.h"
#include "core/log.h"
#include "i18n/i18n.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>
#include <system_error>

namespace viewer {

  namespace {
    constexpr Logger kLog("viewer");
    constexpr std::array kNames = {"document", "letter", "application", "report", "minutes", "cv"};
    constexpr std::chrono::hours kForgotten{24 * 7};

    std::filesystem::path folder(const StateStore& state) { return state.path().parent_path() / "new"; }

    std::filesystem::path startersFolder() {
      std::error_code ec;
      const std::filesystem::path installed = ANDROMEDA_NEW_INSTALLED;
      return std::filesystem::is_directory(installed, ec) ? installed : std::filesystem::path(ANDROMEDA_NEW_BUILT);
    }
  } // namespace

  std::vector<Starter> starters() {
    std::vector<Starter> all;
    const std::filesystem::path from = startersFolder();
    for (const std::string name : kNames) {
      std::error_code ec;
      if (auto path = from / (name + ".docx"); std::filesystem::is_regular_file(path, ec)) {
        all.push_back({.path = std::move(path), .name = i18n::tr("viewer.new." + name), .note = i18n::tr("viewer.new." + name + "-note")});
      }
    }
    return all;
  }

  std::filesystem::path makeNew(const StateStore& state, const std::filesystem::path& from, const std::string& name) {
    std::error_code ec;
    std::filesystem::create_directories(folder(state), ec);
    std::string own = (folder(state) / "XXXXXX").string();
    if (ec || mkdtemp(own.data()) == nullptr) {
      kLog.warn("no new document: {}", ec ? ec.message() : std::strerror(errno));
      return {};
    }
    const std::filesystem::path path = std::filesystem::path(own) / (name + from.extension().string());
    std::filesystem::copy_file(from, path, ec);
    // The one it comes from belongs to the system, and may be read only.
    if (ec || ::chmod(path.c_str(), 0600) != 0) {
      kLog.warn("no new document from {}: {}", from.string(), ec ? ec.message() : std::strerror(errno));
      std::filesystem::remove_all(own, ec);
      return {};
    }
    return path;
  }

  bool isNew(const StateStore& state, const std::filesystem::path& path) {
    return path.has_parent_path() && path.parent_path().parent_path() == folder(state);
  }

  void dropNew(const StateStore& state, const std::filesystem::path& path) {
    if (!isNew(state, path)) {
      return;
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);
    std::filesystem::remove(path.parent_path(), ec); // only when nothing else is in it
  }

  void clearNew(const StateStore& state, const std::vector<std::filesystem::path>& kept) {
    std::error_code ec;
    std::vector<std::filesystem::path> old;
    for (const auto& own : std::filesystem::directory_iterator(folder(state), ec)) {
      for (const auto& file : std::filesystem::directory_iterator(own.path(), ec)) {
        std::error_code gone;
        const auto time = file.last_write_time(gone);
        if (!gone && std::filesystem::file_time_type::clock::now() - time > kForgotten && !std::ranges::contains(kept, file.path())) {
          old.push_back(file.path());
        }
      }
    }
    for (const auto& path : old) {
      dropNew(state, path);
    }
  }

} // namespace viewer
