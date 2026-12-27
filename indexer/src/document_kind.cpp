#include "extract.h"
#include "file_kind.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <iterator>
#include <utility>

namespace andromeda::index {

  namespace {
    // Documents only: source and config files are found by name; their text would be mostly vendored code
    // (a home here: 168k such files, 1.7 GB of text, against 6.8k documents). Of photos and audio only the metadata is
    // indexed (camera, date, keywords; title, artist, album).
    constexpr std::pair<std::string_view, DocumentKind> kDocuments[] = {
        {"txt", DocumentKind::Text},   {"md", DocumentKind::Text},   {"markdown", DocumentKind::Text},
        {"rst", DocumentKind::Text},   {"org", DocumentKind::Text},  {"tex", DocumentKind::Text},
        {"csv", DocumentKind::Text},   {"tsv", DocumentKind::Text},  {"srt", DocumentKind::Text},
        {"vtt", DocumentKind::Text},
        {"html", DocumentKind::Html},  {"htm", DocumentKind::Html},  {"xhtml", DocumentKind::Html},
        {"pdf", DocumentKind::Pdf},
        {"odt", DocumentKind::Zip},    {"ods", DocumentKind::Zip},   {"odp", DocumentKind::Zip},
        {"docx", DocumentKind::Zip},   {"xlsx", DocumentKind::Zip},  {"pptx", DocumentKind::Zip},
        {"epub", DocumentKind::Zip},
        {"jpg", DocumentKind::Photo},  {"jpeg", DocumentKind::Photo}, {"tif", DocumentKind::Photo},
        {"tiff", DocumentKind::Photo}, {"heic", DocumentKind::Photo}, {"heif", DocumentKind::Photo},
        {"webp", DocumentKind::Photo}, {"avif", DocumentKind::Photo}, {"png", DocumentKind::Photo},
        {"dng", DocumentKind::Photo},  {"cr2", DocumentKind::Photo},  {"cr3", DocumentKind::Photo},
        {"nef", DocumentKind::Photo},  {"arw", DocumentKind::Photo},  {"raf", DocumentKind::Photo},
        {"orf", DocumentKind::Photo},
        {"3fr", DocumentKind::Photo}, {"crw", DocumentKind::Photo}, {"dcr", DocumentKind::Photo}, {"erf", DocumentKind::Photo},
        {"fff", DocumentKind::Photo}, {"gpr", DocumentKind::Photo}, {"iiq", DocumentKind::Photo}, {"k25", DocumentKind::Photo},
        {"kdc", DocumentKind::Photo}, {"mef", DocumentKind::Photo}, {"mos", DocumentKind::Photo}, {"mrw", DocumentKind::Photo},
        {"nrw", DocumentKind::Photo}, {"ori", DocumentKind::Photo}, {"pef", DocumentKind::Photo}, {"rw2", DocumentKind::Photo},
        {"rwl", DocumentKind::Photo}, {"sr2", DocumentKind::Photo}, {"srf", DocumentKind::Photo}, {"srw", DocumentKind::Photo},
        {"x3f", DocumentKind::Photo},
        {"mp3", DocumentKind::Audio},  {"flac", DocumentKind::Audio}, {"ogg", DocumentKind::Audio},
        {"oga", DocumentKind::Audio},  {"opus", DocumentKind::Audio}, {"m4a", DocumentKind::Audio},
        {"aac", DocumentKind::Audio},  {"wav", DocumentKind::Audio},  {"aiff", DocumentKind::Audio},
        {"aif", DocumentKind::Audio},  {"wma", DocumentKind::Audio},
    };

    constexpr std::pair<std::string_view, FileKind> kKindOf[] = {
        {"pdf", FileKind::Pdf},
        {"png", FileKind::Image},     {"jpg", FileKind::Image},    {"jpeg", FileKind::Image},  {"gif", FileKind::Image},
        {"webp", FileKind::Image},    {"avif", FileKind::Image},   {"heic", FileKind::Image},  {"heif", FileKind::Image},
        {"jxl", FileKind::Image},     {"bmp", FileKind::Image},    {"tif", FileKind::Image},   {"tiff", FileKind::Image},
        {"svg", FileKind::Image},     {"ico", FileKind::Image},    {"psd", FileKind::Image},   {"xcf", FileKind::Image},
        {"dng", FileKind::Image},     {"cr2", FileKind::Image},    {"cr3", FileKind::Image},   {"nef", FileKind::Image},
        {"arw", FileKind::Image},     {"raf", FileKind::Image},    {"orf", FileKind::Image},
        {"rw2", FileKind::Image},     {"pef", FileKind::Image},    {"srw", FileKind::Image},   {"nrw", FileKind::Image},
        {"3fr", FileKind::Image}, {"crw", FileKind::Image}, {"dcr", FileKind::Image}, {"erf", FileKind::Image},
        {"fff", FileKind::Image}, {"gpr", FileKind::Image}, {"iiq", FileKind::Image}, {"k25", FileKind::Image},
        {"kdc", FileKind::Image}, {"mef", FileKind::Image}, {"mos", FileKind::Image}, {"mrw", FileKind::Image},
        {"ori", FileKind::Image}, {"rwl", FileKind::Image}, {"sr2", FileKind::Image}, {"srf", FileKind::Image},
        {"x3f", FileKind::Image},
        {"mts", FileKind::Video},
        {"mp4", FileKind::Video},     {"mkv", FileKind::Video},    {"webm", FileKind::Video},  {"mov", FileKind::Video},
        {"avi", FileKind::Video},     {"m4v", FileKind::Video},    {"wmv", FileKind::Video},   {"flv", FileKind::Video},
        {"mpg", FileKind::Video},     {"mpeg", FileKind::Video},   {"3gp", FileKind::Video},   {"ogv", FileKind::Video},
        {"m2ts", FileKind::Video},    {"vob", FileKind::Video},
        {"mp3", FileKind::Audio},     {"flac", FileKind::Audio},   {"ogg", FileKind::Audio},   {"oga", FileKind::Audio},
        {"opus", FileKind::Audio},    {"m4a", FileKind::Audio},    {"aac", FileKind::Audio},   {"wav", FileKind::Audio},
        {"wma", FileKind::Audio},     {"aiff", FileKind::Audio},   {"aif", FileKind::Audio},   {"mid", FileKind::Audio},
        {"midi", FileKind::Audio},    {"wv", FileKind::Audio},     {"ape", FileKind::Audio},   {"alac", FileKind::Audio},
        {"aifc", FileKind::Audio},    {"mka", FileKind::Audio},    {"mpc", FileKind::Audio},   {"tta", FileKind::Audio},
        {"dsf", FileKind::Audio},
        {"doc", FileKind::Doc},       {"docx", FileKind::Doc},     {"odt", FileKind::Doc},     {"rtf", FileKind::Doc},
        {"txt", FileKind::Doc},       {"md", FileKind::Doc},       {"markdown", FileKind::Doc}, {"rst", FileKind::Doc},
        {"org", FileKind::Doc},       {"tex", FileKind::Doc},      {"epub", FileKind::Doc},    {"pages", FileKind::Doc},
        {"xls", FileKind::Sheet},     {"xlsx", FileKind::Sheet},   {"ods", FileKind::Sheet},   {"csv", FileKind::Sheet},
        {"tsv", FileKind::Sheet},     {"numbers", FileKind::Sheet},
        {"ppt", FileKind::Slides},    {"pptx", FileKind::Slides},  {"odp", FileKind::Slides},  {"key", FileKind::Slides},
    };

    // The extension of a file name as written, or empty.
    std::string_view extensionIn(std::string_view name) {
      const std::size_t dot = name.rfind('.');
      return dot == std::string_view::npos || dot == 0 ? std::string_view() : name.substr(dot + 1);
    }

    // An extension of up to 8 bytes as one number; 0 for none and for a longer one.
    constexpr std::uint64_t packed(std::string_view ext) {
      std::uint64_t number = 0;
      if (ext.size() <= sizeof(number)) {
        for (const char c : ext) {
          number = (number << 8) | static_cast<unsigned char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
        }
      }
      return number;
    }

    // kKindOf by packed(ext), sorted: loading the names of a home asks for the kind of every file.
    constexpr auto kKindByExt = [] {
      std::array<std::pair<std::uint64_t, FileKind>, std::size(kKindOf)> sorted{};
      std::ranges::transform(kKindOf, sorted.begin(), [](const auto& kind) { return std::pair(packed(kind.first), kind.second); });
      std::ranges::sort(sorted);
      return sorted;
    }();
    static_assert(kKindByExt.front().first != 0, "an extension longer than 8 bytes");

    constexpr std::pair<std::string_view, FileKind> kKindWords[] = {
        {"folder", FileKind::Folder}, {"repo", FileKind::Repo},   {"pdf", FileKind::Pdf},   {"image", FileKind::Image},
        {"video", FileKind::Video},   {"audio", FileKind::Audio}, {"doc", FileKind::Doc},
        {"sheet", FileKind::Sheet},   {"slides", FileKind::Slides},
    };
  } // namespace

  FileKind fileKind(std::string_view name, EntryType type) {
    switch (type) {
      case EntryType::Folder:
        return FileKind::Folder;
      case EntryType::Repo:
        return FileKind::Repo;
      case EntryType::File:
        break;
    }
    const std::uint64_t ext = packed(extensionIn(name));
    const auto* it = std::ranges::lower_bound(kKindByExt, ext, {}, &std::pair<std::uint64_t, FileKind>::first);
    return it != kKindByExt.end() && it->first == ext ? it->second : FileKind::Other;
  }

  EntryType entryTypeOf(int stored) {
    switch (stored) {
      case 0:
        return EntryType::File;
      case 2:
        return EntryType::Repo;
      default:
        return EntryType::Folder;
    }
  }

  std::optional<FileKind> parseKind(std::string_view word) {
    const auto* it = std::ranges::find(kKindWords, word, &std::pair<std::string_view, FileKind>::first);
    return it != std::end(kKindWords) ? std::optional(it->second) : std::nullopt;
  }

  std::string extensionOf(std::string_view name) {
    std::string ext(extensionIn(name));
    for (char& c : ext) {
      c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return ext;
  }

  DocumentKind documentKind(std::string_view name) {
    const std::string ext = extensionOf(name);
    const auto* it = std::ranges::find(kDocuments, ext, &std::pair<std::string_view, DocumentKind>::first);
    return it != std::end(kDocuments) ? it->second : DocumentKind::None;
  }

  bool extractable(std::string_view name) { return documentKind(name) != DocumentKind::None; }

  std::uint32_t documentRules() {
    std::uint32_t hash = 2166136261U; // FNV-1a
    const auto add = [&](std::uint8_t byte) { hash = (hash ^ byte) * 16777619U; };
    for (const auto& [ext, kind] : kDocuments) {
      std::ranges::for_each(ext, [&](char c) { add(static_cast<std::uint8_t>(c)); });
      add(static_cast<std::uint8_t>(kind));
    }
    return hash;
  }

} // namespace andromeda::index
