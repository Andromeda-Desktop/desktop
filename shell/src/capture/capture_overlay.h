#pragma once

#include "capture/capture_bar.h"
#include "capture/capture_selection.h"
#include "capture/capture_session_owner.h"
#include "capture/screen_text.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class RenderContext;
class Renderer;
class Surface;
class WaylandConnection;
struct KeyboardEvent;
struct PointerEvent;
struct wl_surface;

namespace capture {

  // Where a picture that was taken with Copy or Save goes, instead of where the settings say.
  enum class ConfirmAction : std::uint8_t { None, ForceClipboard, ForceSave };

  // The selection screen over every output: what will be taken stays bright, and the capture bar offers the choice of
  // it. Each output has a surface for the picture and, over it, one for the loupe and the sizes and one for the bar.
  class CaptureOverlay {
  public:
    struct Setup {
      capture_selection::Mode mode = capture_selection::Mode::Area;
      bool bar = false;
      // A newly drawn area is taken when its drag ends.
      bool takeOnDraw = false;
      std::optional<LogicalRect> lastArea;
      BarSettings settings;
      // Reads the held screens in Mode::Text; without it there is no such mode. Outlives the overlay.
      ScreenText* text = nullptr;
      float uiScale = 1.0F;
      BottomTaken bottomTaken;
    };
    // Each runs after the input event that asked for it, so it may destroy the overlay.
    struct Callbacks {
      std::function<void(capture_session::Target target, ConfirmAction action, std::uint8_t delay)> take;
      // With the area that was on the screen, if any.
      std::function<void(std::optional<LogicalRect>)> cancel;
      std::function<void(const std::string&)> failure;
      std::function<void(const BarSettings&)> change;
      std::function<void()> otherFolder;
      // The text of the target is wanted. The overlay stays as it is until the held screens are let go.
      std::function<void(const TextTarget& target)> copyText = {};
      // Mode::Text begins on these screens, or ends without any. Runs at once and keeps the overlay.
      std::function<void(std::vector<capture_selection::Screen> screens)> textMode = {};
    };

    // Gets its surfaces ready and shows nothing until show().
    CaptureOverlay(WaylandConnection& wayland, RenderContext& renderContext, Setup setup, Callbacks callbacks);
    ~CaptureOverlay();
    CaptureOverlay(const CaptureOverlay&) = delete;
    CaptureOverlay& operator=(const CaptureOverlay&) = delete;

    // `view` is what the still shows; empty over the live screens. Its textures outlive the overlay.
    void show(HeldView view);
    [[nodiscard]] bool shown() const noexcept { return m_shown; }
    // Bottom first: what a still must draw above its screens.
    [[nodiscard]] std::vector<wl_surface*> surfaces() const;
    [[nodiscard]] bool ownsSurface(const wl_surface* surface) const noexcept;
    bool onPointerEvent(const PointerEvent& event);
    bool onKeyboardEvent(const KeyboardEvent& event);
    // True when the surfaces were made anew.
    bool onOutputChange();
    void focusBar();
    void choose(capture_selection::Mode mode);
    // What the reader of the held screens knows changed.
    void textChanged();

  private:
    struct Screen;

    void rebuildDesktop();
    [[nodiscard]] float takenOf(const Screen& screen);
    void createSurfaces();
    void destroySurfaces();
    // What the still holds of this screen, or the output's mode when it holds nothing.
    [[nodiscard]] HeldView::Screen heldOf(wl_output* output) const;
    void preparePicture(Screen& screen);
    void showGround(Screen& screen);
    void failToDraw();
    void takeMemory();
    // Nothing but the dim is on any picture surface.
    [[nodiscard]] bool plain() const noexcept;
    void givePicture(Screen& screen);
    void givePictures();
    void giveHud(Screen& screen);
    void prepareHud(Screen& screen);
    void prepareBar(Screen& screen);
    void buildHud(Screen& screen);
    void updatePicture(Screen& screen);
    void updateMarks(Screen& screen);
    void updateHint(Screen& screen, Renderer& renderer);
    void updateSizePill(Screen& screen, Renderer& renderer);
    void updateLoupe(Screen& screen, Renderer& renderer);
    void updateBar(Screen& screen, Renderer& renderer);
    void hudGlass(Screen& screen);
    void barGlass(Screen& screen);

    capture_selection::Action feed(const capture_selection::Event& event);
    void refresh();
    void take(ConfirmAction action);
    void copyText(const TextTarget& target);
    void announceText();
    void cancel(std::optional<LogicalRect> abandoned);
    void press(Screen& screen, const PointerEvent& event);
    void release(const PointerEvent& event);
    void applyCursor(std::uint32_t serial);
    bool keyInMenu(const KeyboardEvent& event);
    void tab(bool reverse);
    void moveBar(const Screen& to);

    [[nodiscard]] Screen* screenOf(const Surface* surface) const noexcept;
    [[nodiscard]] Screen* barScreen() const noexcept;
    [[nodiscard]] const Screen* sizePillScreen(const LogicalRect& area) const noexcept;
    [[nodiscard]] std::string sizeText(const LogicalRect& area) const;
    [[nodiscard]] std::string hintText() const;
    [[nodiscard]] const HeldView::Window* heldWindow(const std::string& identifier) const noexcept;

    WaylandConnection& m_wayland;
    RenderContext& m_renderContext;
    HeldView m_view;
    Callbacks m_callbacks;
    bool m_hasBar = false;
    bool m_takeOnDraw = false;
    float m_uiScale = 1.0F;
    BottomTaken m_bottomTaken;
    // What the dock and bars took when a screen's picture first showed. An auto-hide dock goes away under the overlay
    // and stays on the picture.
    struct Taken {
      std::string output;
      int width = 0;
      int height = 0;
      float bottom = 0.0F;
    };
    std::vector<Taken> m_taken;
    BarSettings m_settings;
    ScreenText* m_text = nullptr;

    capture_selection::State m_state;
    capture_selection::Desktop m_desktop;
    std::vector<std::unique_ptr<Screen>> m_screens;
    std::unique_ptr<CaptureBar> m_bar;
    // The connector name of the screen that has the bar.
    std::string m_barOutput;
    // The connector name of the screen that the pointer is on.
    std::string m_pointerOutput;
    // The pointer has entered a surface of the overlay, and the bar is on that screen.
    bool m_barSettled = false;
    // The area of the last screenshot before this one, and the last that was placed on this screen.
    std::optional<LogicalRect> m_earlierArea;
    std::optional<LogicalRect> m_sessionArea;
    capture_selection::Point m_pointer;
    // The button went down on a picture and is not up yet.
    bool m_pressed = false;
    std::uint32_t m_lastPressTime = 0;
    capture_selection::Point m_lastPressAt;
    bool m_shown = false;
    // The overlay has answered: nothing more is read.
    bool m_done = false;
    bool m_failed = false;
    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  };

} // namespace capture
