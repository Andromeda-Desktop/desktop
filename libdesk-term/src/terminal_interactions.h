#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace term {

  // A press becomes a drag selection once the pointer is 4 logical px away: a tap can straddle a cell edge.
  [[nodiscard]] constexpr bool dragStarted(float x, float y, float startX, float startY) {
    const float dx = x - startX;
    const float dy = y - startY;
    return dx * dx + dy * dy > 16.0F;
  }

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
