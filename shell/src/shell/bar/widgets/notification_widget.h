#pragma once

#include "shell/bar/widget.h"

struct wl_output;
class Box;
class Glyph;
class Label;
class Node;
class NotificationManager;

class NotificationWidget : public Widget {
public:
  struct Options {
    bool hideWhenNoUnread = false;
    // The unread count (99+) on the bell's corner instead of the dot.
    bool showCount = false;
    // Side of the square cell the symbol sits in; 0, or more than the bar's own height, fits the symbol.
    int cellSize = 0;
  };

  NotificationWidget(NotificationManager* manager, wl_output* output, Options options);

  void create() override;
  // The capsule's cross size: the count stays inside it, since a capsule clips.
  void setCapsuleCross(float cross) noexcept { m_capsuleCross = cross; }

private:
  void onGestureDispatch(noctalia::bar::Gesture gesture, const noctalia::bar::WidgetAction& action) override;
  void doLayout(Renderer& renderer, float containerWidth, float containerHeight) override;
  void doUpdate(Renderer& renderer) override;
  void refreshIndicatorState();
  float layoutCountBadge(Renderer& renderer);
  [[nodiscard]] const std::string& shownGlyph() const;

  NotificationManager* m_manager = nullptr;
  Glyph* m_glyph = nullptr;
  Node* m_dot = nullptr;
  Box* m_countBadge = nullptr;
  Label* m_countLabel = nullptr;
  std::size_t m_unreadCount = 0;
  bool m_hideWhenNoUnread = false;
  bool m_showCount = false;
  int m_cellSize = 0;
  float m_capsuleCross = 0.0F;
  bool m_hasNotifications = false;
  bool m_dndEnabled = false;
  std::string m_glyphName = "bell";
  bool m_openedPanelByClick = false;
};
