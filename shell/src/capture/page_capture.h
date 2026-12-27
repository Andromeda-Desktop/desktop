#pragma once

#include "compositors/area_scroller.h"
#include "capture/capture_bar.h"
#include "capture/capture_session_owner.h"
#include "capture/page_preview.h"
#include "capture/page_scroller.h"
#include "capture/page_stitcher.h"
#include "capture/page_view.h"
#include "compositors/screencopy_capture.h"
#include "core/timer_manager.h"

#include <functional>
#include <memory>
#include <string>
#include <variant>
#include <vector>

class RenderContext;
struct wl_callback;
struct wl_output;

namespace capture {

  // Grows the page of one screen's area: one picture is asked for, stitched on a worker and then the next is asked for,
  // which the compositor gives once the screen has changed. A page that rests costs nothing.
  class PageCapture final : public GrowingPage {
  public:
    // What the surfaces around the area are drawn with; without a render context there are none.
    struct Surfaces {
      RenderContext* renderContext = nullptr;
      float uiScale = 1.0F;
      BottomTaken bottomTaken;
    };

    // `live` names this object while it lives. `done` comes from the event loop. `scrolling` gets true when the page
    // starts to scroll by itself and false when that is over, at the latest as this is destroyed.
    PageCapture(
        ShellWaylandConnection& wayland, const capture_session::PageTarget& target, Surfaces surfaces,
        std::function<void(bool)> scrolling, PageCapture*& live, std::function<void(PageResult)> done
    );
    ~PageCapture() override;
    PageCapture(const PageCapture&) = delete;
    PageCapture& operator=(const PageCapture&) = delete;

    void finish() override;
    // The area's screen may be gone.
    void outputsChanged();
    // Null before the first picture was asked for.
    [[nodiscard]] PageView* view() const noexcept { return m_view.get(); }

  private:
    struct Starting {};
    // A picture is in flight; `closes`: it was asked for after finish(), so the page ends with it.
    struct Asking {
      ScreencopyCapture::When when;
      bool closes;
    };
    struct Stitching {
      bool closes;
    };
    // Nothing more fits: no picture is asked for.
    struct Full {};
    // The page is being made into one picture.
    struct Joining {};
    struct Over {};
    using Step = std::variant<Starting, Asking, Stitching, Full, Joining, Over>;

    // Made by the worker from one picture.
    struct Added {
      page_stitcher::Outcome outcome;
      // The newest end of the page, where this picture changed it.
      ScreencopyImage preview = {};
      int width = 0;
      int height = 0;
    };

    void start();
    void showSurfaces();
    void ask(ScreencopyCapture::When when);
    void arrived(std::optional<ScreencopyImage> image, const std::string& error);
    void stitched(Added added);
    // The hint's button: the page starts to scroll by itself, or stops.
    void toggleScrolling();
    // What the planner asked for.
    void perform(const std::vector<page_scroller::Action>& actions);
    void settled();
    void showScrolling();
    void reportScrolling(bool scrolling);
    void join();
    void failed(std::string reason);
    void end(PageResult result);
    [[nodiscard]] bool screenPresent() const noexcept;

    static void handleFence(void* data, wl_callback* callback, std::uint32_t serial);

    ShellWaylandConnection& m_wayland;
    Surfaces m_surfaces;
    PageCapture*& m_live;
    std::function<void(PageResult)> m_done;
    std::function<void(bool)> m_scrolling;
    // What m_scrolling was told last.
    bool m_reportedScrolling = false;
    ScreencopyCapture m_capture;
    wl_output* m_output = nullptr;
    // The area within its screen.
    LogicalRect m_region;
    double m_scale = 1.0;
    // finish() was called.
    bool m_ending = false;
    Step m_step = Starting{};
    // Only the worker touches it while m_step is Stitching or Joining.
    std::shared_ptr<page_stitcher::PageStitcher> m_stitcher = std::make_shared<page_stitcher::PageStitcher>();
    // As m_stitcher; null without surfaces.
    std::shared_ptr<PagePreview> m_preview;
    std::unique_ptr<PageView> m_view;
    page_scroller::PageScroller m_scroller;
    // Lives while the page scrolls by itself.
    std::unique_ptr<AreaScroller> m_wheel;
    Timer m_quiet;
    // The timer ran out while the worker had a picture.
    bool m_quietDue = false;
    bool m_pageEnd = false;
    // Scrolling by itself gave up on the place: the hint says so until the page goes on.
    bool m_gaveUp = false;
    wl_callback* m_fence = nullptr;
    std::string m_failure;
    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  };

} // namespace capture
