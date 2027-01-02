#pragma once

#include "countdown/countdown.h"
#include "util/string_utils.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <format>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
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
  // The user's timers, which share one place: the next to end, and how many there are. The faces count them down
  // (live_running_face.h). `first` has no name when the user gave none or someone else sees the screen.
  struct Timers {
    countdown::Item first;
    std::size_t count = 1;
  };
  std::optional<Timers> timers;
  // A press opens this panel at the place itself, and closes it again; unset: `open`.
  std::string panel;
  // The rest face of a timed activity: Call and Agent rest in every bar; Recording rests only in a bar lane, a row
  // keeps its card.
  // Status (untimed, a paused job) rests in every bar as its glyph beside the clock; hover shows the card.
  enum class Compact : std::uint8_t { Call, Agent, Recording, Status };
  Compact compact = Compact::Call;
  // Shows over a fullscreen window: a ringing call.
  bool overFullscreen = false;
  // The app it belongs to (its desktop entry id), whose icon in the taskbar and the dock carries the progress.
  std::string appId;
  // The card itself is what the user needs: speech controls, what became of copied text. It stays by the clock beside
  // live places too, and no place repeats it.
  bool card = false;
  // The subtitle is the user's own text: left out while someone else sees the screen.
  bool ownText = false;
  // Read aloud: a second row with the speed and the sentence controls.
  struct Transport {
    std::string speed;
    std::vector<std::string> speeds;
    std::size_t chosen = 0;
    std::function<void(std::size_t)> pick;
    bool paused = false;
    std::function<void()> back;
    std::function<void()> toggle;
    std::function<void()> forward;
  };
  std::optional<Transport> transport;
  // Voice typing: the last loudness values from 0 to 1, oldest first.
  std::optional<std::array<float, 6>> levels;
  // A button with words at the card's end, such as Read Aloud; a primary one takes the accent fill.
  struct TextAction {
    std::string label;
    std::function<void()> run;
    bool primary = false;
  };
  std::optional<TextAction> textAction;
  // The symbol rests without the accent: nothing came of what the card answers.
  bool quiet = false;
  // Runs with true while the pointer or the keyboard is on the card, with false when it leaves.
  std::function<void(bool)> held;
};

namespace live_activity {

  // m:ss, or h:mm:ss from one hour.
  [[nodiscard]] inline std::string elapsedText(std::chrono::steady_clock::time_point since) {
    const auto secs = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - since).count();
    const long long s = std::max<long long>(0, secs);
    return s >= 3600 ? std::format("{}:{:02}:{:02}", s / 3600, s / 60 % 60, s % 60) : std::format("{}:{:02}", s / 60, s % 60);
  }

} // namespace live_activity

// The place of each feature's activities among all, the most important first. What became of copied text answers the
// user's last act; a script download rests behind speech.
enum class LiveRank : std::uint8_t {
  Call,
  AppCall,
  Agent,
  CopiedText,
  Speech,
  TextDownload,
  Recording,
  SessionEnd,
  Timers,
  PausedJobs,
  Shutdown,
  WaitingSession,
  FileJobs,
  StoreInstalls,
  Transfer,
  CameBack,
};

// Everything running now, the most important first. Each feature adds a source (app/live/live_sources.h); every live
// surface reads the items.
class LiveActivities {
public:
  // Appends what the feature runs now. `watched`: someone else sees the screen, so nothing personal is named.
  using Source = std::function<void(std::vector<LiveActivity>& items, bool watched)>;

  void add(LiveRank rank, Source source) { m_sources[rank] = std::move(source); }
  // A feature that runs one thing at most. `card`: see LiveActivity::card.
  void addOne(LiveRank rank, std::string key, bool card, std::function<std::optional<LiveActivity>()> source) {
    add(rank, [key = std::move(key), card, source = std::move(source)](std::vector<LiveActivity>& items, bool watched) {
      if (std::optional<LiveActivity> activity = source(); activity.has_value()) {
        activity->key = key;
        activity->card = card;
        if (watched && activity->ownText) {
          activity->subtitle.clear();
        }
        items.push_back(std::move(*activity));
      }
    });
  }
  // What a source says changed: `refresh` gathers again and hands the items to every live surface.
  void setRefresh(std::function<void()> refresh) { m_refresh = std::move(refresh); }
  void refresh() const { m_refresh(); }
  // What every source runs now, by rank.
  [[nodiscard]] std::vector<LiveActivity> gather() const {
    std::vector<LiveActivity> items;
    for (const auto& [rank, source] : m_sources) {
      source(items, m_watched);
    }
    return items;
  }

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

  // The progress apps report themselves (launcher_entries.h), by lowercase app id.
  void setAppProgress(std::map<std::string, float> progress) { m_appProgress = std::move(progress); }
  // What the icon of an app shows, 0..1; nothing when no work of it has a known end. Several jobs show their mean.
  [[nodiscard]] std::optional<float> progressOf(std::string_view appId) const {
    const std::string id = StringUtils::toLower(std::string(appId));
    float sum = 0.0F;
    int count = 0;
    for (const LiveActivity& item : m_items) {
      if (item.progress.has_value() && !item.appId.empty() && StringUtils::toLower(item.appId) == id) {
        sum += *item.progress;
        ++count;
      }
    }
    if (count > 0) {
      return sum / static_cast<float>(count);
    }
    const auto it = m_appProgress.find(id);
    return it == m_appProgress.end() ? std::nullopt : std::optional{it->second};
  }

  // Someone else sees the screen, or will: it is shared or recorded. What runs still shows, but no name does: not of a
  // person, a file, a device or an event, in the tooltip neither.
  void setWatched(bool watched) noexcept { m_watched = watched; }
  [[nodiscard]] bool watched() const noexcept { return m_watched; }

private:
  std::map<LiveRank, Source> m_sources;
  std::function<void()> m_refresh = [] {};
  std::vector<LiveActivity> m_items;
  std::map<std::string, float> m_appProgress;
  bool m_watched = false;
};
