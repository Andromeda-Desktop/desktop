#pragma once

#include "shell/panel/panel.h"

#include <functional>
#include <string>
#include <vector>

class Button;
class Flex;
class Glyph;
class InputArea;
class Label;
class Toggle;

// The card of safe mode (app/safe_mode.h), under its mark in the bar: why the desktop looks plain, the way back, and
// behind "What is off" a switch per plugin for the next normal start. It opens by itself when safe mode starts.
class SafeModePanel final : public Panel {
public:
  struct Plugin {
    std::string id;
    std::string name;
    bool on = true;
  };
  struct Hooks {
    // Every plugin the user had on when safe mode started; `on` is the switch now.
    std::function<std::vector<Plugin>()> plugins;
    std::function<void(const std::string& id, bool on)> setPlugin;
    std::function<void()> saveReport;
    std::function<void()> leave;
  };
  static constexpr const char* kPanelId = "safe-mode";
  // The open context when nobody asked for it: no button has the focus, as keys meant for an app must not press one.
  static constexpr std::string_view kByItself = "by-itself";

  explicit SafeModePanel(Hooks hooks) : m_hooks(std::move(hooks)) {}

  void create() override;
  void onOpen(std::string_view context) override;
  void onClose() override;
  [[nodiscard]] OutputPolicy outputPolicy() const override { return OutputPolicy::FollowTrigger; }
  [[nodiscard]] float preferredWidth() const override;
  [[nodiscard]] float preferredHeight() const override; // the maximum; it fits its rows
  [[nodiscard]] bool fitsContentHeight() const noexcept override { return true; }
  [[nodiscard]] float measureContentHeight(Renderer& renderer, float contentWidth) override;
  [[nodiscard]] float contentPadding() const noexcept override;
  [[nodiscard]] InputArea* initialFocusArea() const override;

private:
  void doLayout(Renderer& renderer, float width, float height) override;
  void showList(bool on);
  [[nodiscard]] std::unique_ptr<Flex> pluginRow(const Plugin& plugin);

  Hooks m_hooks;
  std::vector<Plugin> m_plugins;
  bool m_listShown = false;
  Flex* m_column = nullptr;
  Flex* m_list = nullptr;
  Glyph* m_chevron = nullptr;
  Label* m_count = nullptr;
  Button* m_leave = nullptr;
};
