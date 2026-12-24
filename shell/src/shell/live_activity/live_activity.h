#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <format>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

struct wl_output;

// One running task: a call, a screen recording, a file job, a transfer. The center island shows the first of them, the
// live places of a bar (live_places.h) show each in its own place.
struct LiveActivity {
  // Names the running thing, not its text: a place keeps the item with this key until it ends.
  std::string key;
  std::string glyph;
  std::string title;
  std::string subtitle;
  bool nameless = false; // a call whose title is no name, since someone else sees the screen
  // The two lines a live place shows, about 14 letters each; empty: the title and the subtitle.
  std::string placeTitle;
  std::string placeSubtitle;
  // 0..1; no bar when empty.
  std::optional<float> progress;
  std::string actionGlyph;
  std::function<void()> action;
  bool actionDestructive = false; // danger fill, for example decline
  bool actionGood = false;        // success fill: answer
  // Shown before the main action, for example mute before decline.
  std::string secondaryGlyph;
  std::function<void()> secondaryAction;
  bool secondaryDestructive = false;
  // Before both, on the island's card alone: silence a call that can be answered.
  std::string thirdGlyph;
  std::function<void()> thirdAction;
  // A click on the island body; unset ignores it.
  std::function<void(wl_output*)> open;
  // Set for an answered call or a running recording: the island rests with the glyph and the elapsed time; hover shows
  // the card.
  std::optional<std::chrono::steady_clock::time_point> since;
  // The rest face of a timed activity: Call rests in every bar; Recording rests only in a bar lane, a row keeps its card.
  // Status (untimed, a paused job) rests in every bar as its glyph beside the clock; hover shows the card.
  enum class Compact : std::uint8_t { Call, Recording, Status };
  Compact compact = Compact::Call;
  // Shows over a fullscreen window: a ringing call.
  bool overFullscreen = false;
};

namespace live_activity {

  // m:ss, or h:mm:ss from one hour.
  [[nodiscard]] inline std::string elapsedText(std::chrono::steady_clock::time_point since) {
    const auto secs = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - since).count();
    const long long s = std::max<long long>(0, secs);
    return s >= 3600 ? std::format("{}:{:02}:{:02}", s / 3600, s / 60 % 60, s % 60) : std::format("{}:{:02}", s / 60, s % 60);
  }

} // namespace live_activity

// Everything running now, the most important first. The application fills it; every live surface reads it.
class LiveActivities {
public:
  void set(std::vector<LiveActivity> items) { m_items = std::move(items); }
  [[nodiscard]] const std::vector<LiveActivity>& items() const noexcept { return m_items; }
  [[nodiscard]] const LiveActivity* find(const std::string& key) const {
    for (const LiveActivity& item : m_items) {
      if (item.key == key) {
        return &item;
      }
    }
    return nullptr;
  }

  // Someone else sees the screen, or will: it is shared or recorded. What runs still shows, but no name does: not of a
  // person, a file, a device or an event, in the tooltip neither.
  void setWatched(bool watched) noexcept { m_watched = watched; }
  [[nodiscard]] bool watched() const noexcept { return m_watched; }

private:
  std::vector<LiveActivity> m_items;
  bool m_watched = false;
};
