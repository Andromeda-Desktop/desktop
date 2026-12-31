#pragma once

#include "core/timer_manager.h"
#include "system/window_rule_settings.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class Box;
class Button;
class Flex;
class Graph;
class Label;
class Node;
class PipeWireService;
class Renderer;
class Segmented;
class Slider;
class Toggle;
struct SystemStats;
namespace compositors::andromeda {
  class AndromedaGames;
}

// The game's part of the stats card, there only while a game is open: how fast it draws and where it stutters, the
// frame limit, the volume of the game and of the voice chat, a picture, a recording, and the way out of the game.
class GamePart {
public:
  struct Hooks {
    compositors::andromeda::AndromedaGames* games = nullptr;
    PipeWireService* audio = nullptr;
    // These act once the card is gone, so that it is in no picture.
    std::function<void()> screenshot;
    std::function<void()> record; // starts, or stops the one that runs
    std::function<bool()> recording;
    std::function<void(const std::string& id)> closeWindow;
    std::function<void()> relayout;
    // The window rule of the game's app, for how it feels and its frame rate. nullopt: no rules to keep them in.
    std::function<std::optional<WindowRuleSettings>(const std::string& appId)> rule;
    // `failed` gets the reason when the compositor refuses the change.
    std::function<void(
        const std::string& appId, const WindowRuleSettings& rule, std::function<void(std::string)> failed
    )>
        setRule;
    std::function<void(bool)> watchApps; // while the part is watched
    // The app that takes much of the processor beside the game of `pid`; empty: none.
    std::function<std::string(int pid)> busyApp;
  };

  explicit GamePart(Hooks hooks) : m_hooks(std::move(hooks)) {}

  // Its parts, for an owner that places them: the card under the stats pill has them in one column, the view around the
  // game on the four sides of it.
  enum class Look : std::uint8_t { Card, Around };
  struct Parts {
    std::unique_ptr<Flex> title;
    std::unique_ptr<Flex> speed;
    std::unique_ptr<Flex> limit;
    std::unique_ptr<Flex> sound;
    std::unique_ptr<Flex> own; // kept for this game alone
    std::unique_ptr<Flex> tools;
    std::unique_ptr<Button> close;
  };
  // `width` is the one of the column with the line, and of the one with the volumes.
  [[nodiscard]] Parts createParts(Look look, float scale, float width);
  // All of them as the card shows them.
  [[nodiscard]] std::unique_ptr<Flex> create(float scale, float width);
  // While the card is open.
  void watch(bool on);
  void sync(const SystemStats& stats);
  void syncGraph(Renderer& renderer);
  void reset(); // the nodes are gone
  [[nodiscard]] const compositors::andromeda::AndromedaGames* games() const noexcept { return m_hooks.games; }
  // Whether a game is open and the part shows.
  [[nodiscard]] bool shown() const noexcept { return m_shown; }
  // "name|value|caption", one to a line, for `msg stats-card`.
  [[nodiscard]] std::string describe() const;

private:
  struct Volume {
    Flex* row = nullptr;
    Slider* slider = nullptr;
    std::vector<std::uint32_t> streams;
  };

  [[nodiscard]] std::unique_ptr<Flex> volumeRow(Volume& volume, const char* glyph, std::string name);
  void syncFrames(const SystemStats& stats);
  void syncSteps(double refresh, double limit);
  void syncSound();
  [[nodiscard]] std::unique_ptr<Flex> ownRows();
  void syncOwn();
  void changeRule(const std::function<void(WindowRuleSettings&)>& change);
  void setText(Label* label, const std::string& text);
  void setShown(Node* node, bool shown);

  Hooks m_hooks;
  float m_scale = 1.0F;
  float m_width = 0.0F;
  Look m_look = Look::Card;
  bool m_watching = false;
  bool m_shown = false;
  Flex* m_root = nullptr; // of the card
  Flex* m_sound = nullptr;
  bool m_syncing = false; // the controls take what they show and tell nobody
  Label* m_title = nullptr;
  Label* m_rate = nullptr;
  Label* m_low = nullptr;
  Label* m_holds = nullptr;
  Node* m_line = nullptr;
  Graph* m_graph = nullptr;
  std::vector<Box*> m_stutters;
  Segmented* m_limit = nullptr;
  std::vector<int> m_steps;
  Volume m_game;
  Volume m_voice;
  Button* m_mic = nullptr;
  Button* m_record = nullptr;
  Flex* m_own = nullptr; // what is kept for this game alone
  Segmented* m_feel = nullptr;
  Toggle* m_fps = nullptr;
  Flex* m_refused = nullptr; // why the last change was not kept
  Label* m_refusedWhy = nullptr;
  std::string m_refusedApp;
  std::string m_refusedReason;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0); // a refusal may arrive after the part is gone
  Button* m_close = nullptr;
  bool m_recordingShown = false;
  bool m_micOffShown = false;
  bool m_closing = false; // the next press closes the game
  Timer m_closeTimer;
};
