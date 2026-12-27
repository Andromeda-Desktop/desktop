#pragma once

#include "capture/page_scroller.h"
#include "compositors/screencopy_capture.h"
#include "core/signal.h"
#include "render/animation/animation_manager.h"
#include "render/scene/input_dispatcher.h"

#include <cstdint>
#include <functional>
#include <memory>

class Box;
class Button;
class Image;
class Label;
class LayerSurface;
class Node;
class RenderContext;
class WaylandConnection;
struct KeyboardEvent;
struct PointerEvent;
struct wl_output;
struct wl_surface;

namespace capture {

  struct PageLayout {
    LogicalRect panel; // within the screen, as `hint`
    LogicalRect image; // within the panel
    LogicalRect hint;
  };

  // The panel right of the area, else left of it, else inside its right edge; the hint at the area's foot. Both stay on
  // the screen and clear of what the dock takes of its lower end.
  [[nodiscard]] PageLayout
  pageLayout(int screenWidth, int screenHeight, const LogicalRect& area, float bottomTaken, float uiScale);

  // What a growing page shows around its area: the dim, the panel and the hint. None of it is in a picture.
  class PageView {
  public:
    enum class Notice : std::uint8_t { Scroll, Lost, Full };
    // The page scrolling by itself, which the hint's button starts and stops; Unavailable has no button.
    enum class Scrolling : std::uint8_t { Unavailable, Idle, Running, PageEnd };
    // Each runs from the event loop, so it may destroy the view.
    struct Callbacks {
      std::function<void()> done;
      std::function<void()> cancel;
      std::function<void()> scroll;
    };

    // `area` is within the screen.
    PageView(
        WaylandConnection& wayland, RenderContext& renderContext, wl_output* output, const LogicalRect& area,
        const PageLayout& layout, float uiScale, Callbacks callbacks
    );
    ~PageView();
    PageView(const PageView&) = delete;
    PageView& operator=(const PageView&) = delete;

    // The page as it is now: its newest end and its size in pixels.
    void show(ScreencopyImage preview, int width, int height);
    void setNotice(Notice notice);
    void setScrolling(Scrolling scrolling);
    // Where its wheel steps go, within the screen.
    [[nodiscard]] page_scroller::Point scrollPoint() const;

    [[nodiscard]] bool ownsSurface(const wl_surface* surface) const noexcept;
    bool onPointerEvent(const PointerEvent& event);
    bool onKeyboardEvent(const KeyboardEvent& event);

  private:
    [[nodiscard]] std::unique_ptr<LayerSurface> open(const LogicalRect& rect, std::uint32_t anchor);
    void prepareDim();
    void preparePanel();
    void prepareHint();
    void act(std::function<void()> action);

    WaylandConnection& m_wayland;
    RenderContext& m_renderContext;
    LogicalRect m_area;
    PageLayout m_layout;
    float m_uiScale;
    Callbacks m_callbacks;

    std::unique_ptr<LayerSurface> m_dim;
    std::unique_ptr<LayerSurface> m_panel;
    std::unique_ptr<LayerSurface> m_hint;
    AnimationManager m_animations;
    AnimationManager m_hintAnimations;
    InputDispatcher m_input;
    InputDispatcher m_hintInput;
    std::unique_ptr<Node> m_dimRoot;
    std::unique_ptr<Node> m_panelRoot;
    std::unique_ptr<Node> m_hintRoot;
    Box* m_panelFill = nullptr;
    Image* m_image = nullptr;
    Label* m_size = nullptr;
    Label* m_text = nullptr;
    Box* m_hintFill = nullptr;
    Button* m_button = nullptr;
    // The button within the screen, empty while there is none.
    LogicalRect m_buttonRect{};
    Scrolling m_scrolling = Scrolling::Unavailable;

    ScreencopyImage m_preview;
    bool m_previewDirty = false;
    int m_width = 0;
    int m_height = 0;
    Notice m_notice = Notice::Scroll;
    // The panel has the keyboard: only after a click on it.
    bool m_focused = false;
    Signal<wl_surface*, bool>::ScopedConnection m_focusConn;
    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  };

} // namespace capture
