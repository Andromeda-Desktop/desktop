#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// What the store says about an app in plain words.
namespace store_words {

  // "Today", "9 days ago", "3 months ago"; empty for an unknown date or one in the future.
  [[nodiscard]] std::string ago(std::int64_t then, std::int64_t now);

  // When a tried app goes: "Goes in 23 hours", "Goes within the hour".
  [[nodiscard]] std::string goes(std::int64_t until, std::int64_t now);

  // The app id of an appstream: address, as links to an app are written; nullopt for anything else. Old links write it
  // with ".desktop" behind, which is also how some ids end ("org.telegram.desktop"): StoreData::find tells.
  [[nodiscard]] std::optional<std::string> appOf(std::string_view address);

  // The path of a file: address, or of a plain absolute path; nullopt for anything else.
  [[nodiscard]] std::optional<std::string> pathOf(std::string_view address);

  // The app of a line of the battery record: a window's own name, or the unit a Flatpak app runs in
  // ("app-flatpak-org.kde.krita-1234.scope").
  [[nodiscard]] std::string appOfUnit(std::string_view name);

  // "3,438"
  [[nodiscard]] std::string grouped(std::uint32_t number);
  // A rounded number for people: "987", "54,000" or "1.1 million".
  [[nodiscard]] std::string count(std::uint64_t number);
  // The mean of ratings: "4.0".
  [[nodiscard]] std::string rating(double mean);

  // A list of apps as a file for people: a line of what it is, then an app id and its name on each line.
  [[nodiscard]] std::string appList(const std::string& about, const std::vector<std::pair<std::string, std::string>>& apps);
  // The ids and names of such a file; anything that is no app id is left out.
  [[nodiscard]] std::vector<std::pair<std::string, std::string>> readAppList(std::string_view text);

  // A failure's reason (StoreJob::reason) as a sentence, for an app from `source` (StoreJob::source; empty is Flathub).
  [[nodiscard]] std::string failure(std::string_view reason, std::string_view source = {});
  // The same for a removal: the app is still there.
  [[nodiscard]] std::string stayed(std::string_view reason, std::string_view source = {});

  // The licence of an app: its source is open to everyone.
  [[nodiscard]] bool openSource(std::string_view license);

} // namespace store_words
