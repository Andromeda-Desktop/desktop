#pragma once

#include <cstdint>
#include <string_view>

namespace andromeda {

  enum class DictationState : uint8_t;
  enum class HoverChoice : uint8_t;

  // What the parts below DesktopShell ask of it.
  class DesktopShellPart {
  public:
    DesktopShellPart(const DesktopShellPart&) = delete;
    DesktopShellPart& operator=(const DesktopShellPart&) = delete;

    virtual void setHoverClick(bool enabled, HoverChoice choice, bool sticky, bool paused) = 0;
    // What the screen magnifier wants the shell to report from accessibility.
    virtual void setZoomFollow(bool caret, bool focus) = 0;
    // Reaches the shell that started the dictation; off ends its ownership.
    virtual void setDictationState(DictationState state) = 0;
    // Commits `text` to the active text input; without one, types it as key presses.
    virtual void insertText(std::string_view text) = 0;
    // Rect is in output coordinates. Shells that bound version 3 get the state on bind and on every change.
    virtual void
    setTextInputState(bool enabled, uint32_t purpose, uint32_t hint, int x, int y, int width, int height) = 0;
    // Reaches only shells that bound version 14.
    virtual void sendTextInputTapped() = 0;

  protected:
    DesktopShellPart() = default;
    ~DesktopShellPart() = default;
  };

} // namespace andromeda
