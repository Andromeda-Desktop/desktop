// Times the index, the window's lists and search per key over 5 000 notes in 40 notebooks, one of them 1 MB.
#include "key_points.h"
#include "notes/index.h"
#include "places.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <malloc.h>
#include <string>
#include <vector>

namespace {

  constexpr int kNotes = 5000;
  constexpr int kNotebooks = 40;

  double since(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
  }

  std::string noteText(int number, std::size_t bytes) {
    static const char* words[] = {"harbour", "ledger", "window", "orchard", "launch", "parking", "ferry", "budget",
                                  "shelf", "garden", "printer", "ticket", "quiet", "meeting", "draft", "lemon"};
    std::string text = "---\nid: bench-" + std::to_string(number) + "\ncreated: 2026-12-01T10:00:00+01:00\n---\n# Note "
        + std::to_string(number) + "\n\n";
    for (std::size_t word = 0; text.size() < bytes; ++word) {
      text += words[(word * 7 + static_cast<std::size_t>(number)) % std::size(words)];
      text += word % 12 == 11 ? "\n" : " ";
    }
    // Four key points a note, 20 000 in all: open, due, highlighted and done. And as many other lines with a day.
    return text + "\n- [ ] call back @2026-12-24 #key\n- [ ] send the ==final list== #key\n- order chairs #key\n"
        + "- [x] book the hall @2026-12-12 #key\n- [ ] ring the printer @2026-12-24 10:00\n- [ ] file it @2026-12-28\n"
        + "- meet the team @2027-01-05 15:00\n- [x] pay the deposit @2026-12-01\n";
  }

  double heapMegabytes() {
    const struct mallinfo2 heap = mallinfo2();
    return static_cast<double>(heap.uordblks + heap.hblkhd) / (1024.0 * 1024.0);
  }

} // namespace

int main() {
  namespace fs = std::filesystem;
  char pattern[] = "/var/tmp/notes-bench-XXXXXX";
  if (mkdtemp(pattern) == nullptr) {
    return 1;
  }
  const fs::path base = pattern;
  const fs::path folder = base / "Notes";
  for (int notebook = 0; notebook < kNotebooks; ++notebook) {
    fs::create_directories(folder / ("Book " + std::to_string(notebook)));
  }
  for (int number = 0; number < kNotes; ++number) {
    const fs::path file = folder / ("Book " + std::to_string(number % kNotebooks))
        / ("Note " + std::to_string(number) + ".md");
    std::ofstream(file) << noteText(number, number == 0 ? 1U << 20 : 2048U);
  }

  const std::atomic<bool> keep{false};
  {
    desk::notes::Index index(folder, base / "index");
    const auto start = std::chrono::steady_clock::now();
    index.refresh(keep);
    std::printf("index from nothing: %.0f ms\n", since(start));
    if (!index.save()) {
      return 1;
    }
  }

  const double empty = heapMegabytes();
  desk::notes::Index index(folder, base / "index");
  auto start = std::chrono::steady_clock::now();
  if (!index.load()) {
    return 1;
  }
  const double loaded = heapMegabytes();
  notes::Catalogue catalogue;
  catalogue.rows = index.rows();
  catalogue.deleted = index.deleted();
  catalogue.lines = index.lines();
  for (int notebook = 0; notebook < kNotebooks; ++notebook) {
    catalogue.notebooks.push_back("Book " + std::to_string(notebook));
  }
  std::printf("cache load and rows: %.1f ms (%zu notes)\n", since(start), catalogue.rows.size());
  std::printf("memory: the index %.1f MB, a catalogue %.1f MB\n", loaded - empty, heapMegabytes() - loaded);

  const std::chrono::year_month_day today = std::chrono::year(2026) / 12 / 24;
  start = std::chrono::steady_clock::now();
  const notes::Counts counts = notes::countPlaces(catalogue, today);
  const auto listed = notes::notesIn(catalogue, {}, today);
  std::printf("counts and the list, on the UI thread: %.1f ms (%zu rows, %zu open key points)\n", since(start),
              listed.size(), counts.keyPoints);

  for (const auto& [filter, name] : {std::pair{notes::PointFilter::Open, "Key Points Open"},
                                     std::pair{notes::PointFilter::Due, "Key Points Due"},
                                     std::pair{notes::PointFilter::Done, "Key Points Done"},
                                     std::pair{notes::PointFilter::Today, "Today"}}) {
    start = std::chrono::steady_clock::now();
    const auto cards = notes::keyCards(catalogue, filter, today);
    const auto places = notes::placeCards(cards, 2, 52.0F, 36.0F, 16.0F, 16.0F);
    std::printf("%s, on the UI thread: %.1f ms (%zu cards, %zu listed lines in all)\n", name, since(start),
                places.size(), catalogue.lines.size());
    start = std::chrono::steady_clock::now();
    const auto held = notes::keepPlaces(cards, notes::keyCards(catalogue, filter, today), catalogue);
    std::printf("  again, cards held in place: %.1f ms (%zu cards)\n", since(start), held.size());
  }

  double worst = 0.0;
  for (const std::string query : {"harbour ledger", "note 4999", "zebra"}) {
    for (std::size_t length = 1; length <= query.size(); ++length) {
      start = std::chrono::steady_clock::now();
      const auto found = index.search(query.substr(0, length), keep);
      worst = std::max(worst, since(start));
      if (!found) {
        return 1;
      }
    }
  }
  std::printf("search per key, worst: %.1f ms\n", worst);

  std::error_code error;
  fs::remove_all(base, error);
  return 0;
}
