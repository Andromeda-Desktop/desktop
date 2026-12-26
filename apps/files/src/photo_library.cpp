#include "photo_library.h"

#include "core/blocking_pool.h"
#include "core/deferred_call.h"
#include "core/files/file_info.h"
#include "core/files/file_model.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "offline_map.h"
#include "protocols/xdg_dirs.h"
#include "state_file.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <format>
#include <fstream>
#include <glib.h>
#include <iterator>
#include <map>
#include <sstream>
#include <sys/stat.h>
#include <system_error>
#include <unordered_map>
#include <utility>

namespace fs = std::filesystem;

namespace {
  constexpr Logger kLog("photo-library");
  constexpr std::int64_t kSecondNs = 1'000'000'000;
  constexpr std::string_view kCacheHead = "andromeda photo library 1";
  constexpr std::size_t kPlacePreview = 5; // photos a place shows on the Places page

  struct Known {
    std::int64_t mtimeNs = 0;
    std::uint64_t size = 0;
    MediaFacts facts;
  };
  using Cache = std::unordered_map<std::string, Known>;

  std::vector<std::string_view> split(std::string_view line, char mark) {
    std::vector<std::string_view> out;
    for (std::size_t at = 0;;) {
      const std::size_t next = line.find(mark, at);
      out.push_back(line.substr(at, next - at));
      if (next == std::string_view::npos) {
        return out;
      }
      at = next + 1;
    }
  }
  template <typename T> bool parse(std::string_view text, T& out) {
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), out);
    return error == std::errc{} && end == text.data() + text.size();
  }

  // One line per file, tabs between: path, time, size, taken, width, height, seconds, latitude, longitude, camera.
  Cache readCache(const fs::path& file) {
    Cache out;
    std::ifstream in(file);
    std::string line;
    if (file.empty() || !std::getline(in, line) || line != kCacheHead) {
      return out;
    }
    while (std::getline(in, line)) {
      const auto parts = split(line, '\t');
      Known known;
      double latitude = 0.0;
      double longitude = 0.0;
      if (parts.size() != 10 || !parse(parts[1], known.mtimeNs) || !parse(parts[2], known.size) || !parse(parts[3], known.facts.taken) ||
          !parse(parts[4], known.facts.width) || !parse(parts[5], known.facts.height) || !parse(parts[6], known.facts.seconds)) {
        continue;
      }
      if (parse(parts[7], latitude) && parse(parts[8], longitude)) {
        known.facts.gps = std::pair{latitude, longitude};
      }
      known.facts.camera = parts[9];
      out.emplace(parts[0], std::move(known));
    }
    return out;
  }

  void writeCache(const fs::path& file, const Cache& cache) {
    std::string out(kCacheHead);
    out += '\n';
    for (const auto& [path, known] : cache) {
      if (path.find_first_of("\t\n") != std::string::npos) {
        continue; // read again each time
      }
      const MediaFacts& f = known.facts;
      std::format_to(std::back_inserter(out), "{}\t{}\t{}\t{}\t{}\t{}\t{}\t", path, known.mtimeNs, known.size, f.taken, f.width, f.height, f.seconds);
      if (f.gps) {
        std::format_to(std::back_inserter(out), "{}\t{}\t", f.gps->first, f.gps->second);
      } else {
        out += "\t\t";
      }
      out += f.camera;
      out += '\n';
    }
    if (writeStateFile(file, out)) {
      ::chmod(file.c_str(), S_IRUSR | S_IWUSR); // it says where photos were taken
    }
  }

  std::string fold(std::string_view text) {
    gchar* folded = g_utf8_casefold(text.data(), static_cast<gssize>(text.size()));
    std::string out = folded != nullptr ? folded : "";
    g_free(folded);
    return out;
  }

  std::string stem(const fs::path& path) { return (path.parent_path() / fold(path.stem().string())).string(); }

  bool isRaw(std::string_view type) {
    static constexpr std::array<std::string_view, 14> kKinds{"dcraw", "adobe-dng", "canon-cr", "nikon-n", "sony-a", "sony-s", "fuji-raf",
                                                             "olympus-orf", "panasonic-r", "pentax-pef", "samsung-srw", "kodak-", "minolta-mrw", "sigma-x3f"};
    return type.starts_with("image/x-") && std::ranges::any_of(kKinds, [&](std::string_view kind) { return type.substr(8).starts_with(kind); });
  }

  std::string dateText(const std::tm& day, const char* format) {
    std::array<char, 96> out{};
    std::string text(out.data(), std::strftime(out.data(), out.size(), format, &day));
    // "%e" pads the day with a space.
    for (std::size_t at = text.find("  "); at != std::string::npos; at = text.find("  ")) {
      text.erase(at, 1);
    }
    return text.starts_with(' ') ? text.substr(1) : text;
  }

  std::tm localDay(std::int64_t seconds) {
    const auto t = static_cast<std::time_t>(seconds);
    std::tm out{};
    ::localtime_r(&t, &out);
    return out;
  }

  std::string dayTitle(const std::tm& day, std::time_t now) {
    const std::tm today = localDay(now);
    if (day.tm_year == today.tm_year && day.tm_yday == today.tm_yday) {
      return i18n::tr("files.photos.today");
    }
    std::tm before = today;
    before.tm_mday -= 1;
    before.tm_hour = 12;
    before.tm_isdst = -1;
    const std::tm yesterday = localDay(::mktime(&before));
    if (day.tm_year == yesterday.tm_year && day.tm_yday == yesterday.tm_yday) {
      return i18n::tr("files.photos.yesterday");
    }
    return dateText(day, day.tm_year == today.tm_year ? "%A, %e %B" : "%A, %e %B %Y");
  }

  // "Pokhara" of "Pokhara, Nepal".
  std::string town(const std::string& place) { return place.substr(0, place.find(',')); }

  std::array<std::string, 12> monthNames() {
    std::array<std::string, 12> out;
    for (int i = 0; i < 12; ++i) {
      std::tm month{};
      month.tm_mday = 1;
      month.tm_mon = i;
      month.tm_year = 126;
      out[static_cast<std::size_t>(i)] = dateText(month, "%B");
    }
    return out;
  }
  const std::array<std::string, 12>& months() {
    static const std::array<std::string, 12> names = monthNames();
    return names;
  }
  constexpr std::array<std::string_view, 12> kEnglishMonths{"january", "february", "march", "april", "may", "june", "july",
                                                            "august", "september", "october", "november", "december"};

  std::string searchWords(const LibraryPhoto& photo, const std::string& camera, const std::string& path) {
    const auto month = static_cast<std::size_t>(std::clamp(photo.day.tm_mon, 0, 11));
    return fold(std::format("{} {} {} {} {} {}{}{}", months()[month], kEnglishMonths[month], photo.day.tm_year + 1900, photo.place, camera,
                            path, photo.video ? " video" : "", photo.raw ? " raw" : ""));
  }
} // namespace

namespace photo_library {

  Answer read(const fs::path& folder, const fs::path& cacheFile, const PlaceOf& placeOf, const std::weak_ptr<bool>& alive) {
    const auto start = std::chrono::steady_clock::now();
    Cache cache = readCache(cacheFile);
    Cache next;
    next.reserve(cache.size());
    std::size_t opened = 0;
    std::map<std::pair<int, int>, std::string> places; // by hundredths of a degree, about 1 km
    auto photos = std::make_shared<Photos>();
    Answer out;
    out.folders.push_back(folder);
    std::error_code ec;
    fs::recursive_directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec);
    for (const fs::recursive_directory_iterator end; !ec && it != end; it.increment(ec)) {
      if (alive.expired()) {
        return {};
      }
      std::error_code typeEc;
      const bool dir = it->is_directory(typeEc);
      if (it->path().filename().native().starts_with('.')) {
        if (dir) {
          it.disable_recursion_pending();
        }
        continue;
      }
      if (dir) {
        out.folders.push_back(it->path());
        continue;
      }
      auto info = statFile(it->path());
      if (!info) {
        continue;
      }
      const std::string type = info->contentType;
      const bool video = type.starts_with("video/");
      if (!video && !type.starts_with("image/")) {
        continue;
      }
      std::string path = it->path().string();
      const auto known = cache.find(path);
      Known now{.mtimeNs = info->mtimeNs, .size = info->size, .facts = {}};
      if (known != cache.end() && known->second.mtimeNs == now.mtimeNs && known->second.size == now.size) {
        now.facts = std::move(known->second.facts);
      } else {
        now.facts = readMediaFacts(it->path(), type, info->mtimeNs);
        ++opened;
      }
      LibraryPhoto photo{.taken = now.facts.taken, .seconds = now.facts.seconds, .video = video, .raw = isRaw(type)};
      photo.aspect = now.facts.width > 0 && now.facts.height > 0 ? static_cast<float>(now.facts.width) / static_cast<float>(now.facts.height)
                                                                 : video ? 16.0F / 9.0F : 1.5F;
      if (now.facts.gps && placeOf) {
        const auto [latitude, longitude] = *now.facts.gps;
        const auto [place, fresh] = places.try_emplace({static_cast<int>(std::lround(latitude * 100.0)), static_cast<int>(std::lround(longitude * 100.0))});
        if (fresh) {
          place->second = placeOf(latitude, longitude);
        }
        photo.place = place->second;
      }
      photo.day = localDay(photo.taken);
      // Paths are searched from the library's folder on: a word in every path would find everything.
      photo.words = searchWords(photo, now.facts.camera, path.substr(std::min(path.size(), folder.native().size())));
      info->addedNs = photo.taken * kSecondNs;
      info->setNameKeepLabel(path);
      photo.row = std::make_shared<const FileInfo>(std::move(*info));
      photos->push_back(std::move(photo));
      next.emplace(std::move(path), std::move(now));
    }
    // The order the Gallery steps through: FileSortKey::Added, descending.
    std::ranges::sort(*photos, [](const LibraryPhoto& a, const LibraryPhoto& b) {
      return FileModelView::before(*a.row, *b.row, {.key = FileSortKey::Added, .descending = true, .foldersFirst = false});
    });
    std::unordered_map<std::string, std::ptrdiff_t> stills;
    for (std::size_t i = 0; i < photos->size(); ++i) {
      if (!(*photos)[i].video) {
        stills.emplace(stem((*photos)[i].row->name), static_cast<std::ptrdiff_t>(i));
      }
    }
    for (LibraryPhoto& photo : *photos) {
      if (photo.video) {
        const auto still = stills.find(stem(photo.row->name));
        photo.still = still != stills.end() ? still->second : -1;
      }
    }
    if (!cacheFile.empty() && (opened > 0 || next.size() != cache.size())) {
      writeCache(cacheFile, next);
    }
    kLog.info("{} photos and videos in {} folders, {} opened, {} ms", photos->size(), out.folders.size(), opened,
              std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count());
    out.photos = std::move(photos);
    return out;
  }

  void load(const fs::path& folder, std::weak_ptr<bool> alive, std::function<void(Answer)> done) {
    BlockingPool::instance().run([folder, alive = std::move(alive), done = std::move(done)] {
      const fs::path cache = fs::path(xdg::cacheHome()) / "andromeda" / "photos" /
                             std::format("library-{:016x}.tsv", static_cast<std::uint64_t>(std::hash<std::string>{}(folder.string())));
      Answer answer = read(folder, cache, [](double latitude, double longitude) {
        return offline_map::nearestPlace(latitude, longitude).value_or(std::string());
      }, alive);
      DeferredCall::callLater([alive, done, answer = std::move(answer)]() mutable {
        if (!alive.expired()) {
          done(std::move(answer));
        }
      });
    });
  }

  Page page(const Photos& photos, const Ask& ask) {
    auto out = std::make_shared<PhotoGrid::Data>();
    out->months.assign(months().begin(), months().end());
    std::vector<std::string> words;
    std::istringstream in(fold(ask.text));
    for (std::string word; in >> word;) {
      while (word.ends_with(',') || word.ends_with('.')) {
        word.pop_back();
      }
      if (!word.empty()) {
        words.push_back(std::move(word));
      }
    }
    std::vector<bool> fits(photos.size());
    for (std::size_t i = 0; i < photos.size(); ++i) {
      const LibraryPhoto& photo = photos[i];
      fits[i] = photo.still < 0 && (ask.tab != Tab::Videos || photo.video) && (ask.tab != Tab::Places || !photo.place.empty()) &&
                (ask.tab != Tab::Starred || (ask.starred && ask.starred(photo.row->name))) &&
                std::ranges::all_of(words, [&](const std::string& word) { return photo.words.contains(word); });
    }
    const auto add = [&](const LibraryPhoto& photo) {
      out->items.push_back({.path = photo.row->name, .aspect = photo.aspect, .seconds = photo.seconds, .video = photo.video, .raw = photo.raw});
    };

    if (ask.tab == Tab::Places) {
      std::map<std::string, std::vector<const LibraryPhoto*>> byPlace;
      std::vector<const std::string*> order; // the place of the newest photo first
      for (std::size_t i = 0; i < photos.size(); ++i) {
        if (!fits[i]) {
          continue;
        }
        const auto [place, fresh] = byPlace.try_emplace(photos[i].place);
        if (fresh) {
          order.push_back(&place->first);
        }
        place->second.push_back(&photos[i]);
      }
      for (const std::string* place : order) {
        const auto& taken = byPlace.at(*place);
        out->sections.push_back({.first = out->items.size(), .title = town(*place),
                                 .detail = i18n::trp("files.photos.count", static_cast<long>(taken.size())), .opens = *place});
        for (std::size_t i = 0; i < std::min(taken.size(), kPlacePreview); ++i) {
          add(*taken[i]);
        }
      }
    } else {
      int day = -1;
      std::vector<std::string> towns; // of the day in hand
      const auto closeDay = [&] {
        for (std::size_t i = 0; i < std::min<std::size_t>(towns.size(), 2); ++i) {
          out->sections.back().detail += (i > 0 ? ", " : "") + towns[i];
        }
        towns.clear();
      };
      for (std::size_t i = 0; i < photos.size(); ++i) {
        if (!fits[i]) {
          continue;
        }
        const LibraryPhoto& photo = photos[i];
        if (const int key = photo.day.tm_year * 400 + photo.day.tm_yday; key != day) {
          closeDay();
          day = key;
          out->sections.push_back({.first = out->items.size(), .title = dayTitle(photo.day, ask.now),
                                   .year = photo.day.tm_year + 1900, .month = photo.day.tm_mon + 1});
        }
        if (std::string name = town(photo.place); !name.empty() && !std::ranges::contains(towns, name)) {
          towns.push_back(std::move(name));
        }
        add(photo);
      }
      closeDay();
    }

    Page result{.data = std::move(out)};
    for (std::size_t i = 0; i < photos.size(); ++i) {
      if (photos[i].still < 0 ? fits[i] : fits[static_cast<std::size_t>(photos[i].still)]) {
        result.rows.push_back(photos[i].row);
      }
    }
    return result;
  }

} // namespace photo_library
