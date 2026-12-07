#pragma once

#include "shell/bar/widget.h"

#include <cstdint>
#include <string>

class Label;
struct wl_output;

class ClockWidget : public Widget {
public:
  enum class Shows : std::uint8_t { Time, Date };

  struct Options {
    Shows shows = Shows::Time;
    std::string format; // empty: shell.time_format or shell.date_format, by `shows`
    // A format of its own takes the hour cycle (12/24 h) of shell.time_format. The layout presets' clocks set it.
    bool followTimeFormat = false;
    std::string verticalFormat;
    std::string tooltipFormat;
    std::string timezone;
    // "compact": a smaller second line, both centred. "even": both lines footnote size, aligned to the trailing edge.
    std::string stackStyle = "compact";
  };

  ClockWidget(wl_output* output, Options options);

  void create() override;
  [[nodiscard]] bool wantsSecondTicks() const override;

private:
  [[nodiscard]] std::string formatTimeText() const;
  [[nodiscard]] std::string formatTooltipText() const;
  void doLayout(Renderer& renderer, float containerWidth, float containerHeight) override;
  void doUpdate(Renderer& renderer) override;
  std::string m_format;
  std::string m_verticalFormat;
  std::string m_tooltipFormat;
  std::string m_timezone;
  // Classified once at construction: wantsSecondTicks() runs on every poll
  // preparation, and the formats never change after the widget is built.
  bool m_labelShowsSeconds = false;
  bool m_tooltipShowsSeconds = false;
  bool m_isVertical = false;
  bool m_stackEven = false;
  Label* m_label = nullptr;
  Label* m_secondaryLabel = nullptr;
  std::string m_lastText;
  std::string m_lastPrimaryText;
  std::string m_lastSecondaryText;
  std::string m_lastTooltipText;
};
