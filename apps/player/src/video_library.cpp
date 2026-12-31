#include "video_library.h"

#include "core/blocking_pool.h"
#include "core/files/media_info.h"
#include "core/log.h"
#include "core/sys/sys.h"
#include "folder_queue.h"
#include "mpv_player.h"
#include "music_library.h"
#include "protocols/async_file_writer.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <glib.h>
#include <iterator>
#include <map>
#include <nlohmann/json.hpp>
#include <sys/stat.h>
#include <system_error>
#include <utility>

namespace fs = std::filesystem;

namespace {
  constexpr Logger kLog("videos");
  constexpr int kCacheVersion = 1;
  constexpr std::size_t kLengthsAtOnce = 8;
  constexpr int kFrameSecond = 3; // in a video that does not say how long it is
} // namespace

VideoLibrary::VideoLibrary(fs::path root, fs::path cacheFile) : m_root(std::move(root)), m_cacheFile(std::move(cacheFile)) {}

VideoLibrary::Places VideoLibrary::places() const {
  Places out{.root = m_root, .home = g_get_home_dir(), .named = {}};
  // Downloads, Desktop, Documents and the like, by their names here.
  for (int i = 0; i < G_USER_N_DIRECTORIES; ++i) {
    if (const char* folder = g_get_user_special_dir(static_cast<GUserDirectory>(i)); folder != nullptr) {
      out.named.emplace_back(folder);
    }
  }
  std::ranges::copy_if(m_found->roots, std::back_inserter(out.named), [&](const fs::path& root) { return root != out.home; });
  return out;
}

std::vector<VideoGroup> VideoLibrary::group(std::vector<VideoFile> videos, const Places& places) {
  std::map<fs::path, std::vector<VideoFile>> byFolder;
  for (VideoFile& video : videos) {
    fs::path folder = video.path.parent_path();
    byFolder[std::move(folder)].push_back(std::move(video));
  }
  const auto newest = [](const VideoGroup& group) { return std::ranges::max(group.videos, {}, &VideoFile::mtimeNs).mtimeNs; };
  // "Dark / S01": a season's folder alone does not say of what.
  const auto titleOf = [&](const fs::path& folder) {
    const fs::path* start = nullptr;
    const auto offer = [&](const fs::path& place) {
      const bool holds = std::ranges::mismatch(place, folder).in1 == place.end();
      if (!place.empty() && holds && (start == nullptr || place.native().size() > start->native().size())) {
        start = &place;
      }
    };
    offer(places.root);
    offer(places.home);
    std::ranges::for_each(places.named, offer);
    if (start == nullptr || *start == folder) {
      return folder.filename().string();
    }
    const fs::path inside = folder.lexically_relative(*start);
    const fs::path above = inside.parent_path().filename();
    return above.empty() ? inside.filename().string() : above.string() + " / " + inside.filename().string();
  };
  VideoGroup loose;
  std::vector<VideoGroup> out;
  for (auto& [folder, files] : byFolder) {
    if (folder == places.root || folder == places.home || files.size() < 2) {
      std::ranges::move(files, std::back_inserter(loose.videos));
      continue;
    }
    std::vector<std::pair<std::string, VideoFile>> named;
    named.reserve(files.size());
    for (VideoFile& file : files) {
      std::string key = MusicLibrary::orderKey(file.path.filename().string());
      named.emplace_back(std::move(key), std::move(file));
    }
    std::ranges::sort(named, {}, [](const auto& one) -> const std::string& { return one.first; });
    VideoGroup& group = out.emplace_back();
    group.title = titleOf(folder);
    for (auto& [key, file] : named) {
      group.videos.push_back(std::move(file));
    }
  }
  std::ranges::stable_sort(out, std::ranges::greater{}, newest);
  std::ranges::stable_sort(loose.videos, std::ranges::greater{}, &VideoFile::mtimeNs);
  if (!loose.videos.empty()) {
    out.insert(out.begin(), std::move(loose));
  }
  return out;
}

VideoLibrary::Lengths VideoLibrary::readCache(const fs::path& file) {
  Lengths out;
  std::ifstream in(file);
  const nlohmann::json cache = nlohmann::json::parse(in, nullptr, false);
  // A damaged cache only costs reading the lengths again.
  try {
    if (cache.is_object() && cache.value("version", 0) == kCacheVersion) {
      for (const auto& [path, one] : cache.at("lengths").items()) {
        out.emplace(path, Length{.mtimeNs = one.at(0).get<std::int64_t>(), .seconds = one.at(1).get<double>()});
      }
    }
  } catch (const nlohmann::json::exception& e) {
    kLog.warn("lengths ignored: {}", e.what());
    out.clear();
  }
  return out;
}

void VideoLibrary::writeCache() {
  nlohmann::json lengths = nlohmann::json::object();
  for (const VideoFile* video : m_all) {
    if (const auto it = m_lengths.find(video->path.native()); it != m_lengths.end()) {
      lengths[it->first] = {it->second.mtimeNs, it->second.seconds};
    }
  }
  nlohmann::json cache{{"version", kCacheVersion}, {"lengths", std::move(lengths)}};
  BlockingPool::instance().run([file = m_cacheFile, cache = std::move(cache)] {
    // A path that is not UTF-8 is stored damaged: its length is read again next time.
    if (!andromeda::writeFileReplacing(file, cache.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace))) {
      kLog.warn("cannot write {}", file.string());
    }
  });
}

void VideoLibrary::scan(std::function<void()> done, std::function<void()> finished) {
  if (std::exchange(m_scanning, true)) {
    return;
  }
  BlockingPool::instance().run<Result>(
      m_root, m_alive,
      [root = m_root, found = m_found, places = places(), cacheFile = m_scanned ? fs::path() : m_cacheFile, alive = m_alive] {
        Result out;
        if (!cacheFile.empty()) {
          out.lengths = std::make_unique<Lengths>(readCache(cacheFile));
        }
        std::vector<VideoFile> videos;
        SeenFiles seen;
        std::vector<fs::path> pending{root};
        // Own walk: a folder that fails to read is skipped, not the rest.
        while (!pending.empty() && *alive) {
          const fs::path folder = std::move(pending.back());
          pending.pop_back();
          std::error_code ec;
          for (fs::directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end && *alive;
               it.increment(ec)) {
            const fs::path& path = it->path();
            if (path.filename().native().starts_with('.')) {
              continue;
            }
            std::error_code type;
            if (it->is_directory(type)) {
              if (!it->is_symlink(type)) {
                pending.push_back(path);
                out.folders.push_back(path);
              }
              continue;
            }
            struct stat st {};
            if (FolderQueue::hasVideoExtension(path) && ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
              seen.add(path, st.st_size);
              videos.push_back({.path = path, .name = path.stem().string(), .mtimeNs = sys::mtimeNs(st)});
            }
          }
          if (ec) {
            kLog.warn("skipped a folder: {}", ec.message());
          }
        }
        for (const FoundFile& file : found_media::outside(*found, root)) {
          if (FolderQueue::hasVideoExtension(file.path) && !found_media::isSample(file.path) && !found_media::isOfPhoto(file.path)
              && seen.add(file.path, file.size)) {
            videos.push_back({.path = file.path, .name = file.path.stem().string(), .mtimeNs = file.mtimeNs});
          }
        }
        out.groups = group(std::move(videos), places);
        return out;
      },
      [this, done = std::move(done), finished = std::move(finished)](Result result) {
        m_scanning = false;
        m_folders = std::move(result.folders);
        if (finished) {
          finished();
        }
        if (result.lengths != nullptr) {
          m_lengths.merge(*result.lengths);
        }
        if (std::exchange(m_scanned, true) && result.groups == m_groups) {
          return;
        }
        m_groups = std::move(result.groups);
        m_all.clear();
        std::vector<NameSearch::Name> names;
        for (const VideoGroup& group : m_groups) {
          for (const VideoFile& video : group.videos) {
            m_all.push_back(&video);
            names.push_back({.name = video.name, .rest = group.title});
          }
        }
        m_count = m_all.size();
        m_search = NameSearch(names);
        kLog.info("{} videos in {} groups", m_count, m_groups.size());
        if (done) {
          done();
        }
      });
}

std::vector<const VideoFile*> VideoLibrary::newest(std::size_t most) const {
  std::vector<const VideoFile*> out = m_all;
  std::ranges::stable_sort(out, std::ranges::greater{}, [](const VideoFile* video) { return video->mtimeNs; });
  out.resize(std::min(out.size(), most));
  return out;
}

std::vector<const VideoFile*> VideoLibrary::search(std::string_view query) const {
  std::vector<const VideoFile*> out;
  for (const std::size_t i : m_search.find(query)) {
    out.push_back(m_all[i]);
  }
  return out;
}

std::optional<double> VideoLibrary::length(const VideoFile& video) {
  if (const auto it = m_lengths.find(video.path.native()); it != m_lengths.end() && it->second.mtimeNs == video.mtimeNs) {
    return it->second.seconds;
  }
  std::erase_if(m_wanted, [&](const VideoFile& other) { return other.path == video.path; });
  m_wanted.push_back(video);
  // Those that a fast scroll left behind are read when they come back.
  constexpr std::size_t kMostWanted = 200;
  if (m_wanted.size() > kMostWanted) {
    m_wanted.erase(m_wanted.begin());
  }
  readLengths();
  return std::nullopt;
}

void VideoLibrary::readLengths() {
  if (m_reading || m_wanted.empty()) {
    return;
  }
  m_reading = true;
  const auto from = m_wanted.end() - static_cast<std::ptrdiff_t>(std::min(kLengthsAtOnce, m_wanted.size()));
  std::vector<VideoFile> batch(from, m_wanted.end());
  m_wanted.erase(from, m_wanted.end());
  using Read = std::vector<std::pair<std::string, Length>>;
  std::vector<fs::path> paths;
  paths.reserve(batch.size());
  for (const VideoFile& video : batch) {
    paths.push_back(video.path);
  }
  BlockingPool::instance().run<Read>(
      paths, m_alive,
      [batch = std::move(batch), alive = m_alive] {
        Read out;
        for (const VideoFile& video : batch) {
          if (*alive) {
            out.emplace_back(video.path.native(), Length{.mtimeNs = video.mtimeNs, .seconds = readLength(video.path)});
          }
        }
        return out;
      },
      [this](const Read& read) {
        m_reading = false;
        for (const auto& [path, length] : read) {
          m_lengths.insert_or_assign(path, length);
        }
        if (m_wanted.empty()) {
          writeCache();
        }
        readLengths();
        if (m_lengthsRead) {
          m_lengthsRead();
        }
      });
}

double VideoLibrary::readLength(const fs::path& path) {
  if (const auto seconds = readMediaInfo(path).seconds; seconds.has_value() && std::isfinite(*seconds)) {
    return *seconds;
  }
  MusicTrack track; // libavformat knows the other containers
  return MusicLibrary::readTags(path, track) && std::isfinite(track.duration) ? track.duration : 0.0;
}

std::optional<thumbnail_pipeline::Pixels> VideoLibrary::picture(const std::string& path, int targetPx) {
  return thumbnail_pipeline::resolve(path, targetPx, [](const std::string& file, int px) -> std::optional<thumbnail_pipeline::Pixels> {
    const auto copy = thumbnail_pipeline::copyPath(file, px);
    if (!copy.has_value()) {
      return std::nullopt; // the file is gone
    }
    if (auto kept = thumbnail_pipeline::readCopy(*copy)) {
      return kept;
    }
    bool noThumbnailer = false;
    if (auto made = thumbnail_pipeline::generateOrNone(file, px, noThumbnailer)) {
      return made;
    }
    if (!noThumbnailer) {
      return std::nullopt; // the sandboxed one failed on this file: its decoder does not run on it in this process
    }
    // No thumbnailer here, or none that knows this video: a frame of our own, a tenth in, past a black start or a title.
    constexpr int kWidth = 320;
    constexpr int kHeight = 180;
    const double seconds = readLength(file);
    const int second = seconds > 0.0 ? static_cast<int>(std::min(seconds / 10.0, 3600.0)) : kFrameSecond;
    auto frame = MpvPlayer::preview(file, second, kWidth, kHeight);
    if (frame.empty() && second > 0) {
      frame = MpvPlayer::preview(file, 0, kWidth, kHeight);
    }
    sys::releaseFreeHeap(); // what the decoder of this frame freed
    if (frame.empty()) {
      return std::nullopt;
    }
    thumbnail_pipeline::writeCopy(*copy, frame, kWidth, kHeight);
    return thumbnail_pipeline::Pixels{.rgba = std::move(frame), .width = kWidth, .height = kHeight};
  });
}
