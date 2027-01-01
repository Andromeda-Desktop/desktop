#include "launcher/wallpaper_provider.h"

#include "config/config_service.h"
#include "core/blocking_pool.h"
#include "core/files/wallpaper_library.h"
#include "core/shared_worker.h"
#include "i18n/i18n.h"
#include "util/file_utils.h"
#include "util/fuzzy_match.h"
#include "util/string_utils.h"
#include "wallpaper/wallpaper_choices.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <filesystem>
#include <system_error>
#include <unordered_set>
#include <vector>

namespace {

  constexpr std::size_t kMaxResults = 50;

  using WallpaperCandidate = WallpaperProvider::Candidate;
  constexpr auto kRescan = std::chrono::seconds(5);

  std::vector<WallpaperCandidate> collectWallpapers(const std::filesystem::path& directory) {
    std::vector<WallpaperCandidate> candidates;
    std::unordered_set<std::string> seen;
    const auto add = [&candidates, &seen](const std::filesystem::path& path) {
      if (!seen.insert(path.string()).second) {
        return;
      }
      WallpaperCandidate candidate;
      candidate.name = wallpaper_library::displayName(path);
      candidate.path = path.string();
      candidate.searchable = StringUtils::toLower(candidate.name + " " + path.parent_path().filename().string());
      candidates.push_back(std::move(candidate));
    };

    std::error_code ec;
    std::ranges::for_each(wallpaper_library::ours(), add);
    // The chosen folder, and what every picker offers beside it.
    for (const std::filesystem::path& folder :
         {directory, wallpaper_library::addedDirectory(), wallpaper_library::packagedDirectory()}) {
      if (folder.empty() || !std::filesystem::is_directory(folder, ec)) {
        continue;
      }
      FileUtils::walkDirectoryTree(
          folder, [](const std::filesystem::directory_entry&) { return true; },
          [&add](const std::filesystem::directory_entry& entry) {
            std::error_code typeEc;
            if (entry.is_regular_file(typeEc) && !typeEc && wallpaper_library::isPicture(entry.path())) {
              add(entry.path());
            }
          }
      );
    }

    std::ranges::sort(candidates, [](const auto& a, const auto& b) {
      return StringUtils::toLower(a.name) < StringUtils::toLower(b.name);
    });
    return candidates;
  }

} // namespace

WallpaperProvider::WallpaperProvider(
    ConfigService* config, WaylandConnection* wayland, std::function<std::string()> directory
)
    : m_config(config), m_wayland(wayland), m_directory(std::move(directory)) {}

std::string WallpaperProvider::displayName() const { return i18n::tr("launcher.providers.wallpaper.title"); }

std::vector<LauncherResult> WallpaperProvider::query(std::string_view text) const {
  if (m_config == nullptr) {
    return {};
  }

  const std::string query = StringUtils::toLower(StringUtils::trim(text));
  const std::string directory = m_directory();
  if (directory != m_scannedDirectory) {
    m_scannedDirectory = directory;
    m_candidates.reset();
    requestScan(directory);
  } else if (std::chrono::steady_clock::now() - m_scannedAt >= kRescan) {
    requestScan(directory);
  }
  const auto candidates = m_candidates;
  if (candidates == nullptr || candidates->empty()) {
    return {};
  }

  std::vector<std::pair<double, const WallpaperCandidate*>> scored;
  scored.reserve(candidates->size());
  for (const auto& candidate : *candidates) {
    const double score = query.empty() ? 0.0 : FuzzyMatch::score(query, candidate.searchable);
    if (query.empty() || FuzzyMatch::isMatch(score)) {
      scored.emplace_back(score, &candidate);
    }
  }

  const auto limit = std::min(scored.size(), kMaxResults);
  std::partial_sort(
      scored.begin(), scored.begin() + static_cast<std::ptrdiff_t>(limit), scored.end(),
      [](const auto& a, const auto& b) { return a.first > b.first; }
  );

  std::vector<LauncherResult> results;
  results.reserve(limit);
  for (std::size_t i = 0; i < limit; ++i) {
    const auto& [score, candidate] = scored[i];
    LauncherResult result;
    result.id = candidate->path;
    result.title = candidate->name;
    result.subtitle = candidate->path;
    result.glyphName = "wallpaper-selector";
    result.iconPath = candidate->path;
    result.score = score;
    results.push_back(std::move(result));
  }
  return results;
}

void WallpaperProvider::requestScan(const std::string& directory) const {
  if (m_scanning) {
    return;
  }
  m_scanning = true;
  m_scannedAt = std::chrono::steady_clock::now();
  SharedWorker::instance().post<std::shared_ptr<const std::vector<Candidate>>>(
      m_alive,
      [directory] { return std::make_shared<const std::vector<Candidate>>(collectWallpapers(directory)); },
      [this, directory](std::shared_ptr<const std::vector<Candidate>> candidates) {
        m_scanning = false;
        if (directory != m_scannedDirectory) {
          requestScan(m_scannedDirectory);
          return;
        }
        const bool changed = m_candidates == nullptr
            || !std::ranges::equal(*m_candidates, *candidates, [](const Candidate& a, const Candidate& b) {
                 return a.path == b.path;
               });
        m_candidates = std::move(candidates);
        m_scannedAt = std::chrono::steady_clock::now();
        if (changed && m_resultsChanged) {
          m_resultsChanged();
        }
      }
  );
}

bool WallpaperProvider::activate(const LauncherResult& result) {
  if (m_config == nullptr || result.id.empty()) {
    return false;
  }
  if (!result.providerId.empty() && result.providerId != id()) {
    return false;
  }

  const std::filesystem::path path(result.id);
  if (!wallpaper_library::isPicture(path)) {
    return false;
  }

  // The file can be on a mount that does not answer: a worker looks, then the pick applies, unless a newer pick or
  // another change of the wallpaper came first.
  const auto shown = [this] {
    const WallpaperChoices& choices = wallpaperChoices(*m_config);
    std::vector<std::string> paths{choices.getDefaultWallpaperPath()};
    if (m_wayland != nullptr) {
      for (const auto& out : m_wayland->outputs()) {
        paths.push_back(choices.getWallpaperPath(out.connectorName));
      }
    }
    return paths;
  };
  BlockingPool::instance().run<bool>(
      path, m_alive,
      [path] {
        std::error_code ec;
        return std::filesystem::is_regular_file(path, ec) && !ec;
      },
      [this, shown, before = shown(), id = result.id, ticket = m_pick.begin()](bool regular) {
        if (regular && m_pick.current(ticket) && shown() == before) {
          apply(id);
        }
      }
  );
  return true;
}

void WallpaperProvider::apply(const std::string& path) {
  WallpaperChoices& choices = wallpaperChoices(*m_config);
  const WallpaperChoices::Batch batch(choices);
  if (m_wayland != nullptr) {
    for (const auto& out : m_wayland->outputs()) {
      if (!out.connectorName.empty()) {
        choices.setWallpaperPath(out.connectorName, path);
      }
    }
  }
  choices.setWallpaperPath(std::nullopt, path);
}
