#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace term {

  class SelectionClicks {
  public:
    static constexpr std::chrono::milliseconds interval{400};

    // Use logical pixels, not cell identity: tiny taps can straddle a cell edge.
    [[nodiscard]] int press(std::uint32_t time, float x, float y) {
      const bool repeat = m_count > 0 && m_count < 3 && time - m_time <= static_cast<std::uint32_t>(interval.count())
                          && within(x, y, m_x, m_y, 10.0F);
      if (!repeat) {
        m_x = x;
        m_y = y;
      }
      m_time = time;
      return m_count = repeat ? m_count + 1 : 1;
    }

    [[nodiscard]] static bool dragStarted(float x, float y, float startX, float startY) {
      return !within(x, y, startX, startY, 4.0F);
    }

    void reset() { m_count = 0; }

  private:
    [[nodiscard]] static bool within(float x, float y, float a, float b, float radius) {
      const float dx = x - a, dy = y - b;
      return dx * dx + dy * dy <= radius * radius;
    }

    std::uint32_t m_time = 0;
    float m_x = 0.0F;
    float m_y = 0.0F;
    int m_count = 0;
  };


  // CR and LF both trigger the paste warning. Count CRLF as one break and don't count a trailing empty line.
  [[nodiscard]] constexpr std::size_t pasteLineCount(std::string_view text) {
    std::size_t lines = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
      if (text[i] == '\r') {
        ++lines;
        if (i + 1 < text.size() && text[i + 1] == '\n') {
          ++i;
        }
      } else if (text[i] == '\n') {
        ++lines;
      }
    }
    return lines + (!text.empty() && text.back() != '\r' && text.back() != '\n' ? 1 : 0);
  }

  using NoticeFocus = std::function<void(const std::string&)>;

  [[nodiscard]] inline auto makeNoticeClickHandler(
      std::weak_ptr<bool> view, bool focus, NoticeFocus showSession, NoticeFocus raiseWindow,
      std::function<void(int)> activate
  ) {
    return [view = std::move(view), focus, showSession = std::move(showSession), raiseWindow = std::move(raiseWindow),
            activate = std::move(activate)](const std::string& token, int button) {
      if (view.expired()) {
        if (focus && raiseWindow) {
          raiseWindow(token);
        }
        return; // A closed terminal cannot receive the action.
      }
      if (focus && showSession) {
        showSession(token);
      }
      if (activate) {
        activate(button);
      }
    };
  }

} // namespace term
