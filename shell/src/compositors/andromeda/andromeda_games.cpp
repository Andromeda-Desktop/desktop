#include "compositors/andromeda/andromeda_games.h"

#include "compositors/andromeda/andromeda_runtime.h"

#include <algorithm>
#include <chrono>
#include <format>
#include <utility>

namespace compositors::andromeda {

  namespace {

    std::string text(const nlohmann::json& row, const char* key) {
      const auto it = row.find(key);
      return it != row.end() && it->is_string() ? it->get<std::string>() : std::string();
    }

    double number(const nlohmann::json& row, const char* key) {
      const auto it = row.find(key);
      return it != row.end() && it->is_number() ? it->get<double>() : 0.0;
    }

    bool flag(const nlohmann::json& row, const char* key) {
      const auto it = row.find(key);
      return it != row.end() && it->is_boolean() && it->get<bool>();
    }

  } // namespace

  AndromedaGames::AndromedaGames(AndromedaRuntime& runtime, Limits limits)
      : AndromedaEventHandler(runtime, {"windows"}), m_limits(std::move(limits)) {
    // The stream sends the windows only when they change, and a game may be open already when the shell starts again.
    if (const auto windows = runtime.commandResult("windows")) {
      AndromedaGames::handleEvent("windows", *windows);
    }
  }

  AndromedaGames::~AndromedaGames() = default;

  void AndromedaGames::changed() const {
    const auto listeners = m_listeners; // one of them may close what another one shows
    for (const auto& [id, callback] : listeners) {
      if (m_listeners.contains(id)) {
        callback();
      }
    }
  }

  int AndromedaGames::listen(std::function<void()> callback) {
    m_listeners.emplace(m_nextListener, std::move(callback));
    return m_nextListener++;
  }

  void AndromedaGames::handleEvent(std::string_view event, const nlohmann::json& data) {
    if (event != "windows" || !data.is_array()) {
      return;
    }
    std::vector<Game> games;
    std::optional<Game> focused;
    std::unordered_set<std::string> open;
    for (const nlohmann::json& row : data) {
      if (!row.is_object() || !flag(row, "game")) {
        continue;
      }
      Game game{
          .id = text(row, "id"),
          .appId = text(row, "app_id"),
          .title = text(row, "title"),
          .pid = static_cast<std::int32_t>(number(row, "pid")),
          .fullscreen = flag(row, "fullscreen"),
          .visible = flag(row, "visible"),
          .output = text(row, "output"),
      };
      if (game.id.empty()) {
        continue;
      }
      open.insert(game.id);
      if (!m_known.contains(game.id) && !game.appId.empty() && m_limits.load) {
        if (const std::optional<std::string> limit = m_limits.load(game.appId)) {
          (void)m_runtime.requestAction(std::format("window-frame-limit:{}/{}", *limit, game.id));
        }
      }
      if (flag(row, "active")) {
        focused = game;
      }
      games.push_back(std::move(game));
    }
    m_known = std::move(open);

    std::optional<Game> next = focused;
    if (!next && !games.empty()) {
      const auto same = std::ranges::find(games, m_current ? m_current->id : std::string(), &Game::id);
      next = same != games.end() ? *same : games.front();
    }
    if (next == m_current) {
      return;
    }
    const bool other = !next || !m_current || next->id != m_current->id;
    m_current = std::move(next);
    if (other) {
      m_frames.reset();
    }
    changed();
  }

  void AndromedaGames::handleStreamReset() {
    m_known.clear();
    m_frames.reset();
    if (std::exchange(m_current, std::nullopt)) {
      changed();
    }
  }

  void AndromedaGames::watch() {
    if (m_watchers++ == 0) {
      read();
      m_tick.startRepeating(std::chrono::seconds(1), [this] { read(); });
    }
  }

  void AndromedaGames::unwatch() {
    if (m_watchers > 0 && --m_watchers == 0) {
      m_tick.stop();
      m_frames.reset();
    }
  }

  void AndromedaGames::read() {
    if (!m_current) {
      return;
    }
    const auto rows = m_runtime.commandResult("frame-rates");
    if (!rows || !rows->is_array()) {
      return;
    }
    const auto row = std::ranges::find_if(*rows, [this](const nlohmann::json& entry) {
      return entry.is_object() && text(entry, "id") == m_current->id;
    });
    if (row == rows->end()) {
      m_frames.reset(); // it has not drawn yet
      changed();
      return;
    }
    Frames frames{.rate = number(*row, "frame_rate"), .limit = number(*row, "frame_limit"), .refresh = number(*row, "refresh_rate")};
    if (const double low = number(*row, "frame_rate_low"); low > 0.0) {
      frames.low = low;
    }
    if (const auto times = row->find("frame_times"); times != row->end() && times->is_array()) {
      for (const nlohmann::json& time : *times) {
        frames.slowest.push_back(time.is_number() ? time.get<float>() : 0.0F);
      }
    }
    m_frames = std::move(frames);
    changed();
  }

  void AndromedaGames::setLimit(double framesPerSecond) {
    if (!m_current) {
      return;
    }
    const std::string limit = framesPerSecond > 0.0 ? std::format("{}", framesPerSecond) : std::string("off");
    (void)m_runtime.requestAction(std::format("window-frame-limit:{}/{}", limit, m_current->id));
    if (m_limits.save && !m_current->appId.empty()) {
      m_limits.save(m_current->appId, limit);
    }
    if (m_frames) {
      m_frames->limit = framesPerSecond;
    }
    changed();
  }

} // namespace compositors::andromeda
