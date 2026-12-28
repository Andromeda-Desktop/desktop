#pragma once

#include "shell/desktop/edit/widget_style.h"
#include "shell/desktop/widget_grid.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class Flex;
class InputDispatcher;
class Label;
class Node;
class Renderer;
class ScrollView;

// The settings of one widget as controls on edit mode's surface: a title over a row for each, which scroll where the
// screen has less room. It draws no ground; the surface puts its glass under it.
class WidgetStylePanel {
public:
  struct Actions {
    // A control moved. Returns the number the setting holds when it is not the one asked for.
    std::function<std::optional<double>(const std::string& key, WidgetSettingValue value)> change;
    // The end of its run of changes.
    std::function<void(const std::string& key)> settle;
  };

  struct Content {
    std::string id;
    std::string title;
    std::vector<settings::WidgetSettingSpec> specs;
    desktop_edit::WidgetSettings settings;
    float width = 0.0F;
    float scale = 1.0F;
  };

  WidgetStylePanel(Node& parent, InputDispatcher& dispatcher, Actions actions);
  ~WidgetStylePanel();

  WidgetStylePanel(const WidgetStylePanel&) = delete;
  WidgetStylePanel& operator=(const WidgetStylePanel&) = delete;

  // Builds the rows again when they, or a value that no control of its own changed, are not those shown. While the
  // pointer holds a control it waits for the release.
  void sync(Renderer& renderer, Content content);
  // The next sync() builds the rows again: a control shows a value that was refused.
  void refuse() noexcept { m_stale = true; }
  // Said beside the title: the widget cannot grow further where it is.
  void setNoRoom(bool noRoom);
  void place(Renderer& renderer, const desktop_widgets::WidgetBox& box);

  // With every row in view.
  [[nodiscard]] float fullHeight() const noexcept { return m_fullHeight; }
  // Where the panel opened; it stays there.
  [[nodiscard]] const std::optional<desktop_widgets::WidgetBox>& box() const noexcept { return m_box; }
  [[nodiscard]] const std::string& id() const noexcept { return m_content.id; }
  [[nodiscard]] Node* root() const noexcept;
  [[nodiscard]] bool layoutDirty() const noexcept;
  void focusFirst();
  void cycleFocus(bool backwards);
  // Focus is on one of its controls.
  [[nodiscard]] bool focused() const;

private:
  void build(Renderer& renderer);
  void clear();

  Node& m_parent;
  InputDispatcher& m_dispatcher;
  Actions m_actions;
  Content m_content;
  // What the controls show, by the changes they made.
  desktop_edit::WidgetSettings m_values;
  std::vector<std::string> m_rows;
  std::optional<desktop_widgets::WidgetBox> m_box;
  float m_fullHeight = 0.0F;
  bool m_stale = true;
  // Its controls go: the focus they lose changes nothing.
  bool m_clearing = false;
  // A picker opened from a row may answer when the panel is gone.
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  Flex* m_panel = nullptr;
  ScrollView* m_scroll = nullptr;
  Label* m_noRoom = nullptr;
};
