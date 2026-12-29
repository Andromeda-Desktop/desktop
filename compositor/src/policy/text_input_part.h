#pragma once

#include <cstdint>
#include <optional>

struct wlr_box;
struct wlr_keyboard;

namespace andromeda {

  // What the parts below InputMethodRelay ask of it.
  class TextInputPart {
  public:
    TextInputPart(const TextInputPart&) = delete;
    TextInputPart& operator=(const TextInputPart&) = delete;

    [[nodiscard]] virtual bool ownsKeyboard(wlr_keyboard* keyboard) const = 0;
    virtual void canonicalizeOwnedKeyboardKeymap(wlr_keyboard* keyboard) const = 0;
    // The focused field's cursor rectangle in layout coordinates, as shown; empty when it reports none.
    [[nodiscard]] virtual std::optional<wlr_box> caretInLayout() const = 0;
    // The focused window went to another place without a commit of its client.
    virtual void caretMoved() = 0;
    // Enters or leaves the focused client's text inputs as the input method, the magnifier, a dictation and the large
    // text need them.
    virtual void refreshTextInputFocus() = 0;

  protected:
    TextInputPart() = default;
    ~TextInputPart() = default;
  };

} // namespace andromeda
