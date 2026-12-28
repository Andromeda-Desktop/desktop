#include "ui/files/file_format.h"

#include <glib.h>

#include "core/files/file_info.h"
#include "i18n/i18n.h"
#include "util/bounded_cache.h"

#include <array>
#include <cctype>
#include <ctime>
#include <format>
#include <gio/gio.h>
#include <string_view>

std::string formatFileSize(std::uint64_t bytes) {
  static constexpr std::array<const char*, 5> kUnits{"bytes", "KB", "MB", "GB", "TB"};
  if (bytes < 1000) {
    return std::format("{} {}", bytes, bytes == 1 ? "byte" : "bytes");
  }
  auto value = static_cast<double>(bytes);
  std::size_t unit = 0;
  while (value >= 1000.0 && unit + 1 < kUnits.size()) {
    value /= 1000.0;
    ++unit;
  }
  return value >= 10.0 ? std::format("{:.0f} {}", value, kUnits[unit]) : std::format("{:.1f} {}", value, kUnits[unit]);
}

std::string formatFileDate(std::int64_t mtimeNs) {
  const std::time_t t = static_cast<std::time_t>(mtimeNs / 1'000'000'000);
  const std::time_t now = std::time(nullptr);
  std::tm local{};
  std::tm today{};
  ::localtime_r(&t, &local);
  ::localtime_r(&now, &today);
  std::array<char, 64> buf{};
  const bool isToday = local.tm_year == today.tm_year && local.tm_yday == today.tm_yday;
  const char* fmt = isToday                                                       ? "%H:%M"
      : local.tm_year == today.tm_year                                             ? "%-d %b, %H:%M"
                                                                                   : "%-d %b %Y";
  std::strftime(buf.data(), buf.size(), fmt, &local);
  return isToday ? i18n::tr("file-browser.today-at", "time", buf.data()) : std::string(buf.data());
}

std::string fileKindLabel(const FileInfo& info) {
  if (info.isDir) {
    return i18n::tr("ui.dialogs.file.entry.folder");
  }
  // g_content_type_get_description reads shared-mime-info; cache per type, it is called per bound row.
  static BoundedCache<std::string, std::string> cache{
      "files.kind-labels", {.entries = 256, .bytes = 32 * 1024},
      [](const std::string& label) { return sizeof label + label.size(); }
  };
  if (const std::string* label = cache.find(info.contentType)) {
    return *label;
  }
  gchar* desc = g_content_type_get_description(info.contentType.c_str());
  std::string out = desc != nullptr ? desc : info.contentType;
  g_free(desc);
  if (!out.empty()) {
    out[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(out[0])));
  }
  cache.put(info.contentType, out);
  return out;
}

const char* fileTypeGlyph(const FileInfo& info) {
  if (info.isDir) {
    return "folder";
  }
  const std::string_view t = info.contentType;
  if (t.starts_with("image/")) {
    return "photo";
  }
  if (t.starts_with("video/")) {
    return "movie";
  }
  if (t.starts_with("audio/")) {
    return "music";
  }
  if (t == "application/pdf") {
    return "file-type-pdf";
  }
  if (t.starts_with("text/")) {
    return "file-text";
  }
  if (t.find("zip") != std::string_view::npos || t.find("tar") != std::string_view::npos
      || t.find("compressed") != std::string_view::npos) {
    return "file-zip";
  }
  return "file";
}

std::string fileNameWrapMarkup(std::string_view name, bool hasExtension) {
  const auto dot = name.rfind('.');
  const auto end = hasExtension && dot != name.npos && dot != 0 && dot + 1 < name.size() ? dot : name.size();
  std::string result;
  const auto escaped = [&](std::string_view part) {
    if (part.empty()) {
      return;
    }
    gchar* text = g_markup_escape_text(part.data(), static_cast<gssize>(part.size()));
    result += text;
    g_free(text);
  };
  std::size_t first = 0;
  for (std::size_t i = 0; i < end; ++i) {
    const char c = name[i];
    if (c == ' ' || c == '-' || c == '_' || c == '.') {
      escaped(name.substr(first, i - first + (c == ' ' ? 0 : 1)));
      if (c == ' ') {
        result += ' ';
      } else if (i + 1 < end) {
        result += "&#8203;";
      }
      first = i + 1;
    }
  }
  if (end < name.size() && first < end) {
    const char* last = g_utf8_find_prev_char(name.data() + first, name.data() + end);
    const auto suffix = last ? static_cast<std::size_t>(last - name.data()) : end;
    escaped(name.substr(first, suffix - first));
    result += "<span allow_breaks=\"false\">";
    escaped(name.substr(suffix));
    result += "</span>";
  } else {
    escaped(name.substr(first));
  }
  return result;
}
