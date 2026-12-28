#pragma once

#include "compositors/andromeda/andromeda_event_handler.h"
#include "core/timer_manager.h"

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace compositors::andromeda {

  // The games that are open, how fast the current one draws, and the frame limit of each, which it keeps for the next
  // time the game starts. It asks for frame rates only while someone watches, so it costs nothing otherwise.
  class AndromedaGames final : public AndromedaEventHandler {
  public:
    struct Game {
      std::string id;
      std::string appId;
      std::string title;
      std::int32_t pid = 0;
      bool fullscreen = false;
      bool visible = false; // on a workspace that shows
      std::string output;   // the connector of its display

      bool operator==(const Game&) const = default;
    };

    struct Frames {
      double rate = 0.0;
      std::optional<double> low;   // the rate of the slowest hundredth
      double limit = 0.0;          // 0: none
      double refresh = 0.0;        // of its display
      std::vector<float> slowest;  // of each tenth of the last ten seconds in ms, oldest first; 0: no frame ended
    };

    struct Limits { // "off" or a number
      std::function<std::optional<std::string>(const std::string& appId)> load; // a game's own
      std::function<void(const std::string& appId, const std::string& limit)> save;
      std::function<std::optional<std::string>()> usual; // of the games without one of their own
      std::function<void(const Game& game)> played;      // it became the current game, or took another title
    };

    AndromedaGames(AndromedaRuntime& runtime, Limits limits);
    ~AndromedaGames() override;

    // The game with the focus, else the one that had it last; none: no game is open.
    [[nodiscard]] const std::optional<Game>& current() const noexcept { return m_current; }
    [[nodiscard]] const std::optional<Frames>& frames() const noexcept { return m_frames; }

    struct Held {
      std::string title;
      double limit = 0.0;
    };
    // The frame limit the compositor holds the current game to, asked now; nothing without a game or a limit.
    [[nodiscard]] std::optional<Held> held();

    // Counted. While watched, frames() is read once a second.
    void watch();
    void unwatch();

    // Of the current game, now and the next time it starts; 0: none.
    void setLimit(double framesPerSecond);

    // The saved limits changed: the open games take them.
    void applyLimits();

    // current() or frames() changed. A listener may take itself off while it is called.
    [[nodiscard]] int listen(std::function<void()> callback);
    void forget(int listener) { m_listeners.erase(listener); }

    void handleEvent(std::string_view event, const nlohmann::json& data) override;
    void handleStreamReset() override;

  private:
    struct Known {
      std::string appId;
      bool ruled = false; // a window rule limits it, which goes before the usual limit
    };
    void read();
    [[nodiscard]] std::optional<std::string> limitOf(const Known& game) const;
    void changed() const;

    Limits m_limits;
    std::map<int, std::function<void()>> m_listeners;
    int m_nextListener = 1;
    std::optional<Game> m_current;
    std::optional<Frames> m_frames;
    std::unordered_map<std::string, Known> m_known; // by window id: those that got their limit already
    int m_watchers = 0;
    Timer m_tick;
  };

} // namespace compositors::andromeda
