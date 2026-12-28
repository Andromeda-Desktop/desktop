#pragma once

#include "model/magnifier_port.h"
#include "output/zoom_view.h"
#include "wlr.h"

#include <optional>
#include <utility>

struct wlr_surface;

namespace andromeda {

  class Output;
  struct PolicyContext;

  // What assistive technology reports of the focused window.
  enum class ZoomTarget : uint8_t { Caret, Focus };

  // The screen magnifier: it owns the settings, the key steps that change them, and which output each cause goes to.
  class Magnifier final : public MagnifierPort {
  public:
    explicit Magnifier(const PolicyContext& context);
    ~Magnifier();
    Magnifier(const Magnifier&) = delete;
    Magnifier& operator=(const Magnifier&) = delete;

    // Takes the configured settings: at startup and after a reload that changed them.
    void configure();
    void outputsChanged() override { apply(); }

    // The key bindings; the settings keep what they set.
    void step(int direction);
    void toggle();
    void turnOff();
    // The large text's fallback: a lens around the pointer while the magnifier is off. Nothing is added while it is on.
    void setLargeText(bool lens);

    // The user moved the pointer; `absolute`: with a device that points at the screen.
    void pointerMoved(bool absolute);
    // The compositor moved it.
    void pointerWarped();
    // The caret of `surface`'s text input, surface-local; null once it has no text input.
    void textCaret(wlr_surface* surface, const wlr_box* rect);
    void textFocusChanged() {
      m_textCaret.reset();
      m_caretLedAt.reset();
    }
    // The caret or focused control of the focused window as assistive technology reports it, window-local.
    void reported(ZoomTarget target, const wlr_box& rect);
    void settle(const Output& output) override;
    // Turns what a finger or pen points at on the screen into the content shown there.
    void contentAt(double& lx, double& ly) const;

    [[nodiscard]] bool followsCaret() const { return m_settings.enabled && m_settings.followCaret; }
    // Tells the shell what its accessibility listener is to report: nothing while off. Locked keeps it, and
    // reported() ignores what arrives.
    void publishFollow();

  private:
    struct Caret {
      wlr_surface* surface = nullptr;
      wlr_box rect{};
    };

    void change(const ZoomSettings& next);
    void apply();
    // What is on screen: the settings, or the large text's lens.
    [[nodiscard]] ZoomSettings shown() const;
    [[nodiscard]] Output* activeOutput() const;
    void activate(Output& output);
    // A drag holds the view still.
    [[nodiscard]] bool dragging() const;
    // Returns where the surface was, when it is on the screen.
    std::optional<std::pair<int, int>> follow(wlr_surface* surface, const wlr_box& rect);

    const PolicyContext& m_context;
    ZoomSettings m_settings;
    bool m_largeText = false;
    // The output of the last pointer, caret or focus; compared, never read, once it may be gone.
    const Output* m_active = nullptr;
    std::optional<Caret> m_textCaret;
    // The surface's place when the text caret last led the view; empty once another cause does.
    std::optional<std::pair<int, int>> m_caretLedAt;
  };

} // namespace andromeda
