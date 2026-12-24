#pragma once

#include "core/timer_manager.h"
#include "shell/bar/widget.h"
#include "shell/bar/widget_custom_image.h"

#include <cstdint>
#include <string>

class ClipboardService;
class Glyph;
class Image;
class InputArea;
class LiveActivities;

class ClipboardWidget : public Widget {
public:
  struct Options {
    std::string glyph = "clipboard";
    std::string customImage;
    bool customImageColorize = false;
  };

  ClipboardWidget(const ClipboardService* clipboard, const LiveActivities* activities, Options options);

  void create() override;

private:
  void doLayout(Renderer& renderer, float containerWidth, float containerHeight) override;
  void doUpdate(Renderer& renderer) override;
  void syncTooltip();

  const ClipboardService* m_clipboard = nullptr;
  const LiveActivities* m_activities = nullptr;
  bool m_watched = false; // someone else sees the screen: the tooltip says no text
  std::uint64_t m_serial = 0;
  Timer m_tick;
  bool m_ticked = false; // the check that answers a copy is up
  InputArea* m_area = nullptr;
  std::string m_barGlyphId;
  WidgetCustomImage m_customImage;
  Glyph* m_glyph = nullptr;
  Image* m_image = nullptr;
};
