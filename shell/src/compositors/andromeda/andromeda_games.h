#pragma once

#include "compositors/andromeda/andromeda_event_handler.h"
#include "core/timer_manager.h"

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <unordered_set>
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

    struct Limits { // by app id; "off" or a number
      std::function<std::optional<std::string>(const std::string& appId)> load;
      std::function<void(const std::string& appId, const std::string& limit)> save;
    };

    AndromedaGames(AndromedaRuntime& runtime, Limits limits);
    ~AndromedaGames() override;

    // The game with the focus, else the one that had it last; none: no game is open.
    [[nodiscard]] const std::optional<Game>& current() const noexcept { return m_current; }
    [[nodiscard]] const std::optional<Frames>& frames() const noexcept { return m_frames; }

    // Counted. While watched, frames() is read once a second.
    void watch();
    void unwatch();

    // Of the current game, now and the next time it starts; 0: none.
    void setLimit(double framesPerSecond);

    // current() or frames() changed. A listener may take itself off while it is called.
    [[nodiscard]] int listen(std::function<void()> callback);
    void forget(int listener) { m_listeners.erase(listener); }

    void handleEvent(std::string_view event, const nlohmann::json& data) override;
    void handleStreamReset() override;

  private:
    void read();
    void changed() const;

    Limits m_limits;
    std::map<int, std::function<void()>> m_listeners;
    int m_nextListener = 1;
    std::optional<Game> m_current;
    std::optional<Frames> m_frames;
    std::unordered_set<std::string> m_known; // windows that got their limit already
    int m_watchers = 0;
    Timer m_tick;
  };

} // namespace compositors::andromeda
