// The photo library: which files are in it, in which order, and what the page makes of them.
#include "photo_library.h"

#include "core/files/file_info.h"
#include "tests/test_main.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <print>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace fs = std::filesystem;
using photo_library::Tab;

namespace {
  int g_failures = 0;

  void expect(bool ok, const std::string& what) {
    if (!ok) {
      std::println(stderr, "photo_library_test: {}", what);
      ++g_failures;
    }
  }

  std::string big(std::uint64_t v, int bytes) {
    std::string out;
    for (int i = bytes - 1; i >= 0; --i) {
      out += static_cast<char>((v >> (8 * i)) & 0xff);
    }
    return out;
  }
  // A JPEG with a camera, a date and, for `degrees` north and east, a place.
  std::string jpeg(std::string_view date, int degrees = 0) {
    const std::string camera = std::string("Pixel 9") + '\0';
    const std::uint64_t entries = degrees != 0 ? 3 : 2;
    const std::uint64_t data = 8 + 2 + entries * 12 + 4;
    const std::uint64_t gps = data + 28;
    std::string tiff = std::string("MM\0*", 4) + big(8, 4) + big(entries, 2) + big(0x0110, 2) + big(2, 2) + big(8, 4) + big(data, 4) +
                       big(0x0132, 2) + big(2, 2) + big(20, 4) + big(data + 8, 4);
    if (degrees != 0) {
      tiff += big(0x8825, 2) + big(4, 2) + big(1, 4) + big(gps, 4);
    }
    tiff += big(0, 4) + camera + std::string(date) + '\0';
    if (degrees != 0) {
      const std::uint64_t at = gps + 2 + 4 * 12 + 4;
      const auto number = static_cast<std::uint64_t>(degrees);
      tiff += big(4, 2) + big(1, 2) + big(2, 2) + big(2, 4) + "N" + std::string(3, '\0') + big(2, 2) + big(5, 2) + big(3, 4) + big(at, 4) +
              big(3, 2) + big(2, 2) + big(2, 4) + "E" + std::string(3, '\0') + big(4, 2) + big(5, 2) + big(3, 4) + big(at + 24, 4) + big(0, 4);
      for (int i = 0; i < 2; ++i) {
        tiff += big(number, 4) + big(1, 4) + big(0, 4) + big(1, 4) + big(0, 4) + big(1, 4);
      }
    }
    const std::string exif = std::string("Exif\0\0", 6) + tiff;
    return "\xff\xd8\xff\xe1" + big(exif.size() + 2, 2) + exif + "\xff\xc0" + big(17, 2) + big(8, 1) + big(1000, 2) + big(2000, 2) + std::string(10, '\1') + "\xff\xd9";
  }

  void put(const fs::path& file, const std::string& bytes) {
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << bytes;
  }

  // "Title|detail: name name; Title: name"
  std::string text(const PhotoGrid::Data& data) {
    std::string out;
    for (std::size_t s = 0; s < data.sections.size(); ++s) {
      const auto& section = data.sections[s];
      out += (s > 0 ? "; " : "") + section.title + (section.detail.empty() ? "" : "|" + section.detail) + ":";
      const std::size_t end = s + 1 < data.sections.size() ? data.sections[s + 1].first : data.items.size();
      for (std::size_t i = section.first; i < end; ++i) {
        out += " " + fs::path(data.items[i].path).stem().string();
      }
    }
    // No translations are loaded here: a missing one is shown as its key.
    for (const auto& [key, word] : {std::pair{std::string("!!files.photos.today!!"), "Today"}, std::pair{std::string("!!files.photos.yesterday!!"), "Yesterday"}}) {
      if (const std::size_t at = out.find(key); at != std::string::npos) {
        out.replace(at, key.size(), word);
      }
    }
    return out;
  }
} // namespace

TEST_MAIN(photo_library) {
  ::setenv("TZ", "Asia/Kathmandu", 1);
  ::tzset();
  const fs::path dir = fs::temp_directory_path() / std::format("photo-library-{}", ::getpid());
  const fs::path cache = dir / "cache" / "library.tsv";
  const fs::path pictures = dir / "Pictures";
  put(pictures / "Camera" / "a.jpg", jpeg("2026:06:10 09:00:00", 28));
  put(pictures / "Camera" / "b.jpg", jpeg("2026:06:10 08:00:00", 10));
  put(pictures / "Camera" / "c.jpg", jpeg("2026:06:09 23:59:59", 28));
  put(pictures / "d.jpg", jpeg("2025:12:31 10:00:00"));
  // A Live Photo: the photo stands for its video, whatever the case of the ending.
  put(pictures / "Camera" / "live.JPG", jpeg("2024:02:29 10:00:00"));
  put(pictures / "Camera" / "live.mov", "x");
  put(pictures / "Trip" / "20240512_101112.mp4", "x");
  put(pictures / ".hidden" / "e.jpg", jpeg("2026:06:10 09:00:00"));
  put(pictures / ".f.jpg", jpeg("2026:06:10 09:00:00"));
  put(pictures / "note.txt", "not a photo");

  int lookups = 0;
  const auto placeOf = [&](double latitude, double) {
    ++lookups;
    return std::string(latitude > 20.0 ? "Pokhara, Nepal" : "New Town, Sea");
  };
  const auto alive = std::make_shared<bool>(true);
  const auto library = photo_library::read({.folder = pictures, .found = {}, .roots = {}}, cache, placeOf, alive);
  expect(library.photos->size() == 7, std::format("photos and videos of every folder, nothing hidden: {}", library.photos->size()));
  expect(library.folders.size() == 3, "every folder is there to watch");
  expect(lookups == 2, "a place is looked up once");
  expect(std::ranges::find(*library.photos, (pictures / "Camera" / "a.jpg").string(), [](const LibraryPhoto& p) { return p.row->name; })->aspect == 2.0F, "a photo's own shape");

  std::tm june{};
  june.tm_year = 126;
  june.tm_mon = 5;
  june.tm_mday = 10;
  june.tm_hour = 12;
  photo_library::Ask ask{.now = ::mktime(&june)};
  const auto shows = [&](Tab tab, const char* words) {
    ask.tab = tab;
    ask.text = words;
    return text(*photo_library::page(*library.photos, ask).data);
  };
  const std::string all = shows(Tab::All, "");
  expect(all == "Today|Pokhara, New Town: a b; Yesterday|Pokhara: c; Wednesday, 31 December 2025: d; "
                "Sunday, 12 May 2024: 20240512_101112; Thursday, 29 February 2024: live", "by day: " + all);
  expect(shows(Tab::Videos, "") == "Sunday, 12 May 2024: 20240512_101112", "videos, without those of Live Photos");
  expect(shows(Tab::All, "june POKHARA") == "Today|Pokhara: a; Yesterday|Pokhara: c", "every word has to fit");
  expect(shows(Tab::All, "New Town, Sea") == "Today|New Town: b", "a place as its heading gives it");
  expect(shows(Tab::All, "2025 pixel").ends_with(": d"), "a year and a camera");
  expect(shows(Tab::All, "trip") == "Sunday, 12 May 2024: 20240512_101112", "a folder");
  expect(shows(Tab::All, "pictures").empty() && shows(Tab::All, "nothing").empty(), "the library's own folder is no word");
  const std::string places = shows(Tab::Places, "");
  expect(places.starts_with("Pokhara|") && places.contains(": a c; New Town|") && places.ends_with(": b"), "by place: " + places);
  ask.starred = [&](const fs::path& path) { return path.filename() == "live.JPG"; };
  expect(shows(Tab::Starred, "") == "Thursday, 29 February 2024: live", "starred");
  expect(photo_library::page(*library.photos, ask).rows.size() == 2, "the Gallery gets the Live Photo's video too");

  // The second read opens only what is new or changed.
  struct stat info{};
  expect(::stat(cache.c_str(), &info) == 0 && (info.st_mode & 0777) == 0600, "only the person can read what the library keeps");
  put(pictures / "Camera" / "b.jpg", jpeg("2023:01:01 08:00:00") + "longer");
  fs::remove(pictures / "d.jpg");
  const auto again = photo_library::read({.folder = pictures, .found = {}, .roots = {}}, cache, placeOf, alive);
  ask = {.now = ask.now};
  const std::string later = shows(Tab::All, ""); // the first library is as it was
  expect(later == all, "a library does not change under the page");
  const std::string changed = text(*photo_library::page(*again.photos, ask).data);
  expect(changed == "Today|Pokhara: a; Yesterday|Pokhara: c; Sunday, 12 May 2024: 20240512_101112; "
                    "Thursday, 29 February 2024: live; Sunday, 1 January 2023: b", "after a change: " + changed);
  std::ofstream(cache, std::ios::binary) << "andromeda photo library 2\nbroken\tline\n" << (pictures / "Camera" / "a.jpg").string() << "\t1\t2\t3\n";
  expect(photo_library::read({.folder = pictures, .found = {}, .roots = {}}, cache, placeOf, alive).photos->size() == 6, "a broken cache is read again");
  expect(photo_library::read({.folder = pictures, .found = {}, .roots = {}}, {}, placeOf, std::weak_ptr<bool>()).photos == nullptr, "a closed window stops the read");


  // Found elsewhere: only what is a photo, no second copy, and nothing of the library's own folder again.
  const fs::path home = dir;
  put(home / "Downloads" / "trek.jpg", jpeg("2026:06:08 09:00:00", 28));
  put(home / "Downloads" / "meme.jpg", "\xff\xd8\xff\xd9");
  put(home / "Downloads" / "a.jpg", jpeg("2026:06:10 09:00:00", 28)); // a copy of Pictures/Camera/a.jpg
  put(home / "Backup" / "trek.jpg", jpeg("2026:06:08 09:00:00", 28));
  put(home / "Backup" / "b.jpg", jpeg("2023:01:02 08:00:00"));
  fs::create_directory_symlink(pictures, home / "Photos link");
  photo_library::Sources sources{.folder = pictures, .found = {}, .roots = {}};
  for (const char* file : {"Downloads/trek.jpg", "Downloads/meme.jpg", "Downloads/a.jpg", "Downloads/gone.jpg", "Backup/trek.jpg", "Backup/b.jpg", "Pictures/Camera/c.jpg"}) {
    sources.found.push_back({.file = home / file, .below = home});
  }
  const auto count = [](const photo_library::Answer& answer, std::string_view part) {
    return std::ranges::count_if(*answer.photos, [&](const LibraryPhoto& p) { return p.row->name.contains(part); });
  };
  const auto wide = photo_library::read(sources, cache, placeOf, alive);
  expect(wide.photos->size() == 8 && count(wide, "Downloads/trek.jpg") == 1 && count(wide, "Backup/b.jpg") == 1, std::format("photos from elsewhere: {}", wide.photos->size()));
  expect(count(wide, "trek.jpg") == 1 && count(wide, "/a.jpg") == 1 && count(wide, "Camera/a.jpg") == 1, "a copy shows once, the one in Pictures first");
  ask.text = "downloads";
  expect(text(*photo_library::page(*wide.photos, ask).data) == "Monday, 8 June|Pokhara: trek", "its folder is a word to search for");
  ask.text = home.filename().string();
  expect(text(*photo_library::page(*wide.photos, ask).data).empty(), "the folders above it are not");
  // A drive that is away, or the index: what was read of its files is kept for when it is back.
  const std::string before = [&] { std::ifstream in(cache); return std::string(std::istreambuf_iterator<char>(in), {}); }();
  (void)photo_library::read({.folder = pictures, .found = {}, .roots = {}}, cache, placeOf, alive);
  const auto lines = [&] {
    std::ifstream in(cache);
    std::string line;
    int elsewhere = 0;
    while (std::getline(in, line)) {
      elsewhere += line.contains("/Downloads/") || line.contains("/Backup/") ? 1 : 0;
    }
    return elsewhere;
  };
  expect(before.contains("/Downloads/meme.jpg") && lines() == 5, std::format("the cache forgot files that were not looked for: {}", lines()));
  (void)photo_library::read({.folder = pictures, .found = {}, .roots = {home / "Backup"}}, cache, placeOf, alive);
  expect(lines() == 3, std::format("the cache keeps files that are gone: {}", lines()));
  sources.folder = home / "Photos link";
  expect(photo_library::read(sources, {}, placeOf, alive).photos->size() == 8, "a library that is a link is not read twice");

  fs::remove_all(dir);
  if (g_failures == 0) {
    std::println("photo_library_test: ok");
  }
  return g_failures == 0 ? 0 : 1;
}
