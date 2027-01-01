#pragma once

#include "agents/agent_list.h"
#include "shell/panel/panel.h"
#include "core/timer_manager.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

class Button;
class Flex;
class Image;
class Label;
class Renderer;

// What an agent does now, under its pill: the picture it sees, and Watch, Pause and Stop. Watch makes the picture large
// and lets the user take over the agent's own desktop.
// With several agents the others stand below, one press away. It closes with the last agent.
class AgentPanel final : public Panel {
public:
  static constexpr auto kPanelId = "agent";
  static constexpr std::string_view kWatchContext = "watch"; // opens it with the large picture

  struct Hooks {
    std::function<const agents::List&()> list;
    std::function<void(const std::string& agent, bool pause)> pause;
    std::function<void(const std::string& agent)> stop;
    std::function<void(const std::string& agent)> takeOver;
    // Starts the pictures of one agent; `got` gets each as PNG bytes. An empty id ends them.
    std::function<void(const std::string& agent, int maxPixels, std::function<void(std::string)> got)> pictures;
  };

  explicit AgentPanel(Hooks hooks);

  void create() override;
  void onOpen(std::string_view context) override;
  void onClose() override;
  [[nodiscard]] OutputPolicy outputPolicy() const override { return OutputPolicy::FollowTrigger; }
  [[nodiscard]] bool shownInCaptures() const override { return false; }

  [[nodiscard]] float preferredWidth() const override;
  [[nodiscard]] float preferredHeight() const override; // the maximum; it fits its content
  [[nodiscard]] bool fitsContentHeight() const noexcept override { return true; }
  [[nodiscard]] float measureContentHeight(Renderer& renderer, float contentWidth) override;
  [[nodiscard]] float contentPadding() const noexcept override;

  // The list changed.
  void refresh();

private:
  void doLayout(Renderer& renderer, float width, float height) override;
  void doUpdate(Renderer& renderer) override;
  void select(const std::string& agent);
  void fillOthers();
  void showOthers();
  void tick();
  [[nodiscard]] float pictureHeight() const;

  Hooks m_hooks;
  std::string m_agent;
  bool m_large = false;
  bool m_open = false;
  std::string m_png; // the picture that waits for the next update
  std::vector<agents::Agent> m_shownOthers;
  Timer m_second;

  Flex* m_root = nullptr;
  Label* m_name = nullptr;
  Label* m_what = nullptr;
  Flex* m_frame = nullptr;
  Image* m_picture = nullptr;
  Label* m_noPicture = nullptr;
  Button* m_watch = nullptr;
  Button* m_takeOver = nullptr;
  Button* m_pause = nullptr;
  Flex* m_others = nullptr;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
