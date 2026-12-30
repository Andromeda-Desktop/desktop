#pragma once

#include "agents/agent_list.h"
#include "shell/panel/panel.h"

#include <array>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>

class Button;
class Checkbox;
class Flex;
class InputArea;
class Label;
class Renderer;

// Asks what an agent may use: a desktop of its own, windows the user picks, or every window. Nothing of the sheet is in
// captures, and Enter answers only once the user has pressed a key or a card, so typing that was meant for an app gives
// no access.
class AgentAccessPanel final : public Panel {
public:
  static constexpr auto kPanelId = "agent-access";

  struct Hooks {
    std::function<const agents::List&()> list;
    std::function<void(const std::string& agent, agents::Scope, const std::vector<std::string>& windows, bool remember)>
        allow;
    std::function<void(const std::string& agent)> refuse;
    // Escape, or the sheet was closed by something else: the agent may ask again.
    std::function<void(const std::string& agent)> dismiss;
    // The sheet is gone: the next question can come.
    std::function<void()> closed;
  };

  explicit AgentAccessPanel(Hooks hooks);

  // The agent whose question is on screen; empty when closed.
  [[nodiscard]] const std::string& shownAgent() const noexcept { return m_agent; }

  void create() override;
  void onOpen(std::string_view context) override;
  void onCloseStarted() override;
  void onClose() override;

  [[nodiscard]] float preferredWidth() const override;
  [[nodiscard]] float preferredHeight() const override; // the maximum; it fits its content
  [[nodiscard]] bool fitsContentHeight() const noexcept override { return true; }
  [[nodiscard]] float measureContentHeight(Renderer& renderer, float contentWidth) override;
  [[nodiscard]] float contentPadding() const noexcept override;
  [[nodiscard]] LayerShellLayer layer() const override { return LayerShellLayer::Overlay; }
  [[nodiscard]] LayerShellKeyboard keyboardMode() const override { return LayerShellKeyboard::Exclusive; }
  [[nodiscard]] bool dismissOnOutsideClick() const override { return false; }
  [[nodiscard]] bool shownInCaptures() const override { return false; }
  [[nodiscard]] std::string panelScreenPosition() const override { return "center"; }
  [[nodiscard]] InputArea* initialFocusArea() const override { return m_focus; }
  [[nodiscard]] bool handleGlobalKey(std::uint32_t sym, std::uint32_t modifiers, bool pressed, bool preedit) override;

private:
  enum class Page : std::uint8_t { Where, Windows };

  void doLayout(Renderer& renderer, float width, float height) override;
  void doUpdate(Renderer& renderer) override;
  void choose(agents::Scope scope);
  void show(Page page);
  void fillWindows();
  void next();
  void back();
  void answered();

  Hooks m_hooks;
  std::string m_agent;
  Page m_page = Page::Where;
  agents::Scope m_scope = agents::Scope::Separate;
  std::set<std::string> m_picked;
  std::vector<agents::Window> m_shownWindows;
  bool m_touched = false;

  Flex* m_root = nullptr;
  InputArea* m_focus = nullptr;
  Label* m_title = nullptr;
  Label* m_from = nullptr;
  Flex* m_saysBox = nullptr;
  Label* m_says = nullptr;
  Flex* m_wherePage = nullptr;
  Flex* m_windowsPage = nullptr;
  Flex* m_windowRows = nullptr;
  std::array<Flex*, 3> m_cards{};
  Flex* m_rememberRow = nullptr;
  Checkbox* m_remember = nullptr;
  Button* m_refuse = nullptr;
  Button* m_allow = nullptr;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
