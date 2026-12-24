#include "playlist_file.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <glib.h>

namespace {
  constexpr std::string_view kHeader = "#EXTM3U";
  constexpr std::string_view kInfo = "#EXTINF:";
  constexpr std::size_t kMaxName = 200; // bytes, below the 255 of a file system

  std::string foldedName(const std::string& name) {
    gchar* folded = g_utf8_casefold(name.c_str(), static_cast<gssize>(name.size()));
    std::string out = folded;
    g_free(folded);
    return out;
  }

  std::string oneLine(std::string text) {
    std::ranges::replace_if(text, [](char c) { return c == '\n' || c == '\r'; }, ' ');
    return text;
  }

  // A song above the playlists' folder is reached by "../", so the music folder can move as a whole.
  std::string entryLine(const std::filesystem::path& path, const std::filesystem::path& folder) {
    if (!path.is_absolute()) {
      return path.string(); // a web address
    }
    const std::filesystem::path near = path.lexically_relative(folder);
    const auto up = std::ranges::count(near, std::filesystem::path(".."));
    std::string line = near.empty() || up > 1 ? path.string() : near.string();
    // "#1 song.flac" must not read as a comment.
    return line.starts_with('#') ? "./" + line : line;
  }

  // The text of one entry: the comments that belong to it and its line, line end included.
  struct Span {
    std::size_t from = 0;
    std::size_t to = 0;
  };

  std::vector<Span> entrySpans(std::string_view text) {
    constexpr std::string_view kMark = "\xEF\xBB\xBF";
    std::vector<Span> out;
    std::size_t from = std::string_view::npos; // where the comments of the next entry begin
    for (std::size_t at = text.starts_with(kMark) ? kMark.size() : 0; at < text.size();) {
      const std::size_t end = std::min(text.find('\n', at), text.size() - 1) + 1;
      std::string_view line = text.substr(at, end - at);
      while (line.ends_with('\n') || line.ends_with('\r')) {
        line.remove_suffix(1);
      }
      if (line.empty() || line.starts_with(kHeader)) {
        from = std::string_view::npos;
      } else if (line.front() == '#') {
        from = std::min(from, at);
      } else {
        out.push_back({.from = std::min(from, at), .to = end});
        from = std::string_view::npos;
      }
      at = end;
    }
    return out;
  }
} // namespace

std::string withEntries(std::string text, const std::vector<PlaylistEntry>& entries, const std::filesystem::path& folder) {
  if (text.empty()) {
    text = std::format("{}\n", kHeader);
  } else if (!text.ends_with('\n')) {
    text += '\n';
  }
  for (const PlaylistEntry& entry : entries) {
    const std::string line = entryLine(entry.path, folder);
    if (line.empty() || line.contains('\n') || line.contains('\r')) {
      continue; // the format has no way to write it
    }
    if (!entry.title.empty()) {
      text += std::format("{}{},{}{}{}\n", kInfo, entry.duration > 0.0 ? std::lround(entry.duration) : -1L, oneLine(entry.artist),
                          entry.artist.empty() ? "" : " - ", oneLine(entry.title));
    }
    text += line;
    text += '\n';
  }
  return text;
}

std::optional<std::string> withoutEntry(std::string_view text, std::size_t index) {
  const std::vector<Span> spans = entrySpans(text);
  if (index >= spans.size()) {
    return std::nullopt;
  }
  return std::string(text.substr(0, spans[index].from)) + std::string(text.substr(spans[index].to));
}

std::optional<std::string> withEntryMoved(std::string_view text, std::size_t from, std::size_t to) {
  const std::vector<Span> spans = entrySpans(text);
  if (from >= spans.size() || to > spans.size()) {
    return std::nullopt;
  }
  if (to == from || to == from + 1) {
    return std::string(text);
  }
  std::string entry(text.substr(spans[from].from, spans[from].to - spans[from].from));
  // The last line of a file can lack its end.
  if (!entry.ends_with('\n')) {
    entry += '\n';
  }
  const std::size_t at = to < spans.size() ? spans[to].from : spans.back().to;
  std::string out;
  out.reserve(text.size() + entry.size() + 1);
  const auto rest = [&](std::size_t begin, std::size_t end) { out += text.substr(begin, end - begin); };
  if (at <= spans[from].from) {
    rest(0, at);
    out += entry;
    rest(at, spans[from].from);
    rest(spans[from].to, text.size());
  } else {
    rest(0, spans[from].from);
    rest(spans[from].to, at);
    if (!out.empty() && !out.ends_with('\n')) {
      out += '\n';
    }
    out += entry;
    rest(at, text.size());
  }
  return out;
}

std::string playlistFileName(std::string_view name) {
  if (!g_utf8_validate(name.data(), static_cast<gssize>(name.size()), nullptr)) {
    return {};
  }
  std::string out;
  for (const char c : name) {
    const auto byte = static_cast<unsigned char>(c);
    out += c == '/' || byte < 0x20 || byte == 0x7F ? '-' : c;
  }
  const auto blank = [](char c) { return c == ' '; };
  out.erase(out.begin(), std::ranges::find_if_not(out, blank));
  // A leading dot would hide the file.
  if (out.starts_with('.')) {
    out.front() = '-';
  }
  if (out.size() > kMaxName) {
    std::size_t cut = kMaxName;
    while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0U) == 0x80U) {
      --cut;
    }
    out.resize(cut);
  }
  while (out.ends_with(' ')) {
    out.pop_back();
  }
  return out;
}

std::string freeName(const std::string& name, const std::vector<std::string>& taken) {
  std::vector<std::string> folded;
  folded.reserve(taken.size());
  for (const std::string& other : taken) {
    folded.push_back(foldedName(other));
  }
  std::string out = name;
  for (int n = 2; std::ranges::contains(folded, foldedName(out)); ++n) {
    out = std::format("{} {}", name, n);
  }
  return out;
}
