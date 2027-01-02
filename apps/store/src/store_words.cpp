#include "store_words.h"

#include "i18n/i18n.h"
#include "protocols/uri.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace {

  std::string tr(std::string_view key) { return i18n::tr("store." + std::string(key)); }

} // namespace

namespace store_words {

  std::string ago(std::int64_t then, std::int64_t now) {
    if (then <= 0 || then > now) {
      return {};
    }
    const long days = static_cast<long>((now - then) / 86'400);
    if (days == 0) {
      return tr("ago.today");
    }
    if (days < 14) {
      return i18n::trp("store.ago.days", days);
    }
    if (days < 60) {
      return i18n::trp("store.ago.weeks", days / 7);
    }
    return days < 730 ? i18n::trp("store.ago.months", days / 30) : i18n::trp("store.ago.years", days / 365);
  }

  std::string grouped(std::uint32_t number) {
    std::string text = std::to_string(number);
    for (std::ptrdiff_t at = std::ssize(text) - 3; at > 0; at -= 3) {
      text.insert(static_cast<std::size_t>(at), 1, ',');
    }
    return text;
  }

  std::string count(std::uint64_t number) {
    if (number >= 995'000) {
      // "1.1 million", and from ten on without the tenth.
      const std::uint64_t tenths = (number + 50'000) / 100'000;
      const std::string whole = std::to_string(tenths / 10);
      return i18n::tr("store.million", "number", tenths < 100 && tenths % 10 != 0 ? whole + "." + std::to_string(tenths % 10) : whole);
    }
    if (number < 1'000) {
      return std::to_string(number);
    }
    // Two digits say enough.
    const std::uint64_t step = number < 10'000 ? 100 : number < 100'000 ? 1'000 : 10'000;
    std::string text = std::to_string((number + step / 2) / step * step);
    return text.insert(text.size() - 3, ",");
  }

  std::string rating(double mean) {
    const auto tenths = static_cast<int>(std::lround(mean * 10.0));
    return std::to_string(tenths / 10) + "." + std::to_string(tenths % 10);
  }

  std::string goes(std::int64_t until, std::int64_t now) {
    const long hours = static_cast<long>((until - now) / 3600);
    return hours < 1 ? tr("try.soon") : i18n::trp("store.try.hours", hours);
  }

  std::optional<std::string> appOf(std::string_view address) {
    constexpr std::string_view kScheme = "appstream:";
    if (!address.starts_with(kScheme)) {
      return std::nullopt;
    }
    address.remove_prefix(kScheme.size());
    while (address.starts_with('/')) {
      address.remove_prefix(1);
    }
    // An Android app's id has its kind before it: "apk/org.fossify.calendar".
    constexpr std::string_view kAndroid = "apk/";
    const bool android = address.starts_with(kAndroid);
    address.remove_prefix(android ? kAndroid.size() : 0);
    address = address.substr(0, address.find_first_of("?#/"));
    const auto plain = [](char c) {
      return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_';
    };
    if (address.empty() || address.size() > 255 || !std::ranges::all_of(address, plain)) {
      return std::nullopt;
    }
    return std::string(android ? kAndroid : std::string_view()) + std::string(address);
  }

  std::optional<std::string> pathOf(std::string_view address) {
    if (address.starts_with('/')) {
      return std::string(address);
    }
    return uri::pathFromFileUri(address);
  }

  std::string appOfUnit(std::string_view name) {
    constexpr std::string_view kFlatpak = "app-flatpak-";
    if (!name.starts_with(kFlatpak) || !name.ends_with(".scope")) {
      return std::string(name);
    }
    name.remove_prefix(kFlatpak.size());
    name = name.substr(0, name.rfind('-'));
    // systemd writes a "-" of the id as "\\x2d".
    std::string id(name);
    for (std::size_t at = id.find("\\x2d"); at != std::string::npos; at = id.find("\\x2d", at)) {
      id.replace(at++, 4, "-");
    }
    return id;
  }

  std::string appList(const std::string& about, const std::vector<std::pair<std::string, std::string>>& apps) {
    std::string text = "# " + about + "\n";
    for (const auto& [id, name] : apps) {
      text += id + "  " + name + "\n";
    }
    return text;
  }

  std::vector<std::pair<std::string, std::string>> readAppList(std::string_view text) {
    std::vector<std::pair<std::string, std::string>> apps;
    while (!text.empty()) {
      std::string_view line = text.substr(0, text.find('\n'));
      text.remove_prefix(std::min(line.size() + 1, text.size()));
      if (line.ends_with('\r')) {
        line.remove_suffix(1);
      }
      const std::string_view first = line.substr(0, line.find_first_of(" \t"));
      const auto id = appOf("appstream:" + std::string(first));
      // An id has a dot at least: "org.kde.krita". Everything else is a remark or another file.
      if (!id || *id != first || !id->contains('.') ||
          std::ranges::any_of(apps, [&](const auto& app) { return app.first == *id; })) {
        continue;
      }
      const std::size_t name = line.find_first_not_of(" \t", first.size());
      apps.emplace_back(*id, name != std::string_view::npos ? std::string(line.substr(name)) : *id);
    }
    return apps;
  }

  std::string failure(std::string_view reason, std::string_view source) {
    constexpr std::array kKnown{"network", "timeout", "space",        "signature", "denied", "gone",
                                "old",     "busy",    "update-first", "conflict",  "needed", "permissions",
                                "changed", "script",  "half",         "broken",    "distribution", "architecture",
                                "runner",  "phone",   "refused",      "android"};
    // Of a file that somebody opened, they mean something else.
    constexpr std::array kFile{"gone", "update-first", "conflict"};
    if (source == "file" && std::ranges::contains(kFile, reason)) {
      return tr("failed.file-" + std::string(reason));
    }
    // These sentences name Flathub.
    constexpr std::array kFlathub{"network", "timeout", "signature", "gone"};
    const bool elsewhere = !source.empty() && source != "flathub" && std::ranges::contains(kFlathub, reason);
    const std::string key(std::ranges::contains(kKnown, reason) ? reason : std::string_view("other"));
    return tr((elsewhere ? "failed.elsewhere-" : "failed.") + key);
  }

  std::string stayed(std::string_view reason, std::string_view source) { return tr("stayed") + " " + failure(reason, source); }

  bool openSource(std::string_view license) {
    return !license.empty() && !license.contains("LicenseRef-proprietary") && !license.contains("LicenseRef-Proprietary");
  }

} // namespace store_words
