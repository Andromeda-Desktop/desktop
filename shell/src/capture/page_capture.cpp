#include "capture/page_capture.h"

#include "compositors/screencopy_util.h"
#include "compositors/shell_wayland_connection.h"
#include "core/blocking_pool.h"
#include "core/deferred_call.h"

#include <algorithm>
#include <cmath>
#include <utility>
#include <wayland-client-protocol.h>

namespace capture {

  PageCapture::PageCapture(
      ShellWaylandConnection& wayland, const capture_session::PageTarget& target, Surfaces surfaces,
      std::function<void(bool)> scrolling, PageCapture*& live, std::function<void(PageResult)> done
  )
      : m_wayland(wayland), m_surfaces(std::move(surfaces)), m_live(live), m_done(std::move(done)),
        m_scrolling(std::move(scrolling)), m_capture(wayland) {
    m_live = this;
    for (const WaylandOutput& output : m_wayland.outputs()) {
      if (output.output != nullptr && output.connectorName == target.output) {
        m_output = output.output;
        m_region = {
            .x = target.rect.x - output.logicalX,
            .y = target.rect.y - output.logicalY,
            .width = target.rect.width,
            .height = target.rect.height,
        };
        m_scale = output.configuredScaleNumerator / 120.0;
      }
    }
    DeferredCall::callLaterIfAlive(m_alive, [this] { start(); });
  }

  PageCapture::~PageCapture() {
    reportScrolling(false);
    if (m_fence != nullptr) {
      wl_callback_destroy(m_fence);
    }
    if (m_live == this) {
      m_live = nullptr;
    }
  }

  void PageCapture::start() {
    if (!std::holds_alternative<Starting>(m_step)) {
      return;
    }
    if (!screenPresent()) {
      end(std::unexpected(PageFailure{.screenRemoved = true}));
      return;
    }
    showSurfaces();
    ask(ScreencopyCapture::When::Now);
  }

  void PageCapture::showSurfaces() {
    const auto& outputs = m_wayland.outputs();
    const auto screen = std::ranges::find(outputs, m_output, &WaylandOutput::output);
    if (m_surfaces.renderContext == nullptr || screen == outputs.end()) {
      return;
    }
    const float taken = m_surfaces.bottomTaken ? m_surfaces.bottomTaken(m_output) : 0.0F;
    const PageLayout layout = pageLayout(
        screen->effectiveLogicalWidth(), screen->effectiveLogicalHeight(), m_region, taken, m_surfaces.uiScale
    );
    m_preview = std::make_shared<PagePreview>(
        static_cast<int>(std::lround(layout.image.width * m_scale)),
        static_cast<int>(std::lround(layout.image.height * m_scale))
    );
    m_view = std::make_unique<PageView>(
        m_wayland, *m_surfaces.renderContext, m_output, m_region, layout, m_surfaces.uiScale,
        PageView::Callbacks{
            .done = [this] { finish(); },
            .cancel = [this] { end(std::unexpected(PageFailure{.cancelled = true})); },
            .scroll = [this] { toggleScrolling(); },
        }
    );
    showScrolling();
  }

  void PageCapture::toggleScrolling() {
    if (m_scroller.running()) {
      perform(m_scroller.handle(page_scroller::Stop{}));
      return;
    }
    if (m_ending
        || std::holds_alternative<Full>(m_step)
        || std::holds_alternative<Joining>(m_step)
        || std::holds_alternative<Over>(m_step)) {
      return;
    }
    const page_scroller::Point point = m_view->scrollPoint();
    m_wheel = m_wayland.areaScroller(m_output, point.x, point.y, [this] {
      DeferredCall::callLaterIfAlive(m_alive, [this] {
        // Not the word about an earlier run.
        if (m_wheel != nullptr && m_wheel->isGone()) {
          perform(m_scroller.handle(page_scroller::Gone{}));
        }
      });
    });
    if (m_wheel == nullptr) {
      return;
    }
    m_pageEnd = false;
    m_gaveUp = false;
    reportScrolling(true);
    perform(m_scroller.handle(page_scroller::Started{}));
  }

  void PageCapture::reportScrolling(bool scrolling) {
    if (std::exchange(m_reportedScrolling, scrolling) != scrolling && m_scrolling) {
      m_scrolling(scrolling);
    }
  }

  void PageCapture::perform(const std::vector<page_scroller::Action>& actions) {
    for (const page_scroller::Action& action : actions) {
      if (const auto* step = std::get_if<page_scroller::Step>(&action)) {
        m_wheel->step(step->notches);
      } else if (const auto* wait = std::get_if<page_scroller::WaitQuiet>(&action)) {
        m_quietDue = false;
        m_quiet.start(wait->time, [this] { settled(); });
      } else {
        m_quiet.stop();
        m_quietDue = false;
        m_wheel.reset();
        reportScrolling(false);
        const page_scroller::Reason reason = std::get<page_scroller::End>(action).reason;
        m_pageEnd = reason == page_scroller::Reason::PageEnd;
        m_gaveUp = reason == page_scroller::Reason::Lost;
        if (m_gaveUp && m_view != nullptr) {
          m_view->setNotice(PageView::Notice::Lost);
        }
      }
    }
    showScrolling();
  }

  void PageCapture::settled() {
    // The picture the worker has comes first: it may show that the page still moves.
    if (std::holds_alternative<Stitching>(m_step)) {
      m_quietDue = true;
      return;
    }
    perform(m_scroller.handle(page_scroller::Quiet{}));
  }

  void PageCapture::showScrolling() {
    if (m_view == nullptr) {
      return;
    }
    m_view->setScrolling(
        !m_wayland.canScrollAreas() ? PageView::Scrolling::Unavailable
            : m_scroller.running()  ? PageView::Scrolling::Running
            : m_pageEnd             ? PageView::Scrolling::PageEnd
                                    : PageView::Scrolling::Idle
    );
  }

  void PageCapture::finish() {
    if (std::exchange(m_ending, true)) {
      return;
    }
    if (m_scroller.running()) {
      perform(m_scroller.handle(page_scroller::Stop{}));
    }
    if (auto* asking = std::get_if<Asking>(&m_step)) {
      if (asking->when == ScreencopyCapture::When::Now) {
        asking->closes = true;
        return;
      }
      // The screen may rest for good: what it shows now is asked for instead.
      m_capture.cancelInFlight();
      ask(ScreencopyCapture::When::Now);
    } else if (std::holds_alternative<Full>(m_step)) {
      join();
    }
  }

  void PageCapture::outputsChanged() {
    // A page that is being joined has all its pictures.
    if (std::holds_alternative<Joining>(m_step) || std::holds_alternative<Over>(m_step) || screenPresent()) {
      return;
    }
    end(std::unexpected(PageFailure{.screenRemoved = true}));
  }

  void PageCapture::ask(ScreencopyCapture::When when) {
    m_step = Asking{.when = when, .closes = m_ending && when == ScreencopyCapture::When::Now};
    m_capture.capture(
        m_output, m_region, false,
        [this](std::optional<ScreencopyImage> image, const std::string& error) { arrived(std::move(image), error); },
        when
    );
  }

  void PageCapture::arrived(std::optional<ScreencopyImage> image, const std::string& error) {
    const auto* asking = std::get_if<Asking>(&m_step);
    if (asking == nullptr) {
      return;
    }
    const auto& outputs = m_wayland.outputs();
    const auto screen = std::ranges::find(outputs, m_output, &WaylandOutput::output);
    if (!image || screen == outputs.end()) {
      failed(error.empty() ? "the screen gave no picture" : error);
      return;
    }
    m_step = Stitching{.closes = asking->closes};
    auto picture = std::make_shared<ScreencopyImage>(std::move(*image));
    BlockingPool::instance().run<Added>(
        m_alive,
        [stitcher = m_stitcher, preview = m_preview, picture, transform = screen->effectiveTransform()] {
          screencopy::orientCaptureForTransform(*picture, transform);
          Added added{.outcome = stitcher->add(*picture)};
          added.width = stitcher->width();
          added.height = stitcher->height();
          if (preview != nullptr
              && (std::holds_alternative<page_stitcher::Started>(added.outcome)
                  || std::holds_alternative<page_stitcher::Grew>(added.outcome))) {
            preview->update(*stitcher, added.outcome, picture->height);
            added.preview = preview->window();
          }
          return added;
        },
        [this](Added added) { stitched(std::move(added)); }
    );
  }

  void PageCapture::stitched(Added added) {
    const auto* stitching = std::get_if<Stitching>(&m_step);
    if (stitching == nullptr) {
      return;
    }
    const page_stitcher::Outcome& outcome = added.outcome;
    const std::vector<page_scroller::Action> actions =
        m_scroller.handle(page_scroller::Picture{.outcome = outcome, .pageRows = added.height});
    // A page that went on after its end has not ended.
    if (std::holds_alternative<page_stitcher::Grew>(outcome)) {
      m_pageEnd = false;
    }
    if (std::holds_alternative<page_stitcher::Grew>(outcome) || std::holds_alternative<page_stitcher::Seen>(outcome)) {
      m_gaveUp = false;
    }
    if (m_view != nullptr) {
      if (added.preview.height > 0) {
        m_view->show(std::move(added.preview), added.width, added.height);
      }
      m_view->setNotice(
          std::holds_alternative<page_stitcher::Full>(outcome)                   ? PageView::Notice::Full
              : m_gaveUp || std::holds_alternative<page_stitcher::Lost>(outcome) ? PageView::Notice::Lost
                                                                                 : PageView::Notice::Scroll
      );
    }
    if (stitching->closes) {
      join();
    } else if (std::holds_alternative<page_stitcher::Full>(outcome)) {
      m_step = Full{};
      if (m_ending) {
        join();
      }
    } else {
      ask(m_ending ? ScreencopyCapture::When::Now : ScreencopyCapture::When::AfterChange);
    }
    perform(actions);
    if (std::exchange(m_quietDue, false)) {
      settled();
    }
  }

  void PageCapture::join() {
    m_step = Joining{};
    BlockingPool::instance().run<ScreencopyImage>(
        m_alive, [stitcher = m_stitcher] { return stitcher->image(); },
        [this](ScreencopyImage page) {
          if (page.rgba.empty()) {
            end(std::unexpected(PageFailure{.reason = "the screen gave no picture"}));
            return;
          }
          end(Picture{.output = {}, .image = {.image = std::move(page), .alternative = {}, .scale = m_scale}});
        }
    );
  }

  // A screen that goes fails its capture before its removal is heard: the fence's answer comes after it.
  void PageCapture::failed(std::string reason) {
    static const wl_callback_listener kFence{.done = &PageCapture::handleFence};
    m_step = Over{};
    m_failure = std::move(reason);
    m_fence = wl_display_sync(m_wayland.display());
    wl_callback_add_listener(m_fence, &kFence, this);
    wl_display_flush(m_wayland.display());
  }

  void PageCapture::handleFence(void* data, wl_callback* callback, std::uint32_t /*serial*/) {
    auto* self = static_cast<PageCapture*>(data);
    wl_callback_destroy(callback);
    self->m_fence = nullptr;
    self->end(std::unexpected(PageFailure{.screenRemoved = !self->screenPresent(), .reason = self->m_failure}));
  }

  void PageCapture::end(PageResult result) {
    m_step = Over{};
    m_quiet.stop();
    m_wheel.reset();
    reportScrolling(false);
    m_capture.cancelInFlight();
    if (m_fence != nullptr) {
      wl_callback_destroy(m_fence);
      m_fence = nullptr;
    }
    // From the event loop: the answer may destroy this, and no call of the capture is under way then.
    DeferredCall::callLaterIfAlive(m_alive, [this, shared = std::make_shared<PageResult>(std::move(result))] {
      if (const auto done = std::exchange(m_done, {})) {
        done(std::move(*shared));
      }
    });
  }

  bool PageCapture::screenPresent() const noexcept {
    return m_output != nullptr
        && std::ranges::find(m_wayland.outputs(), m_output, &WaylandOutput::output) != m_wayland.outputs().end();
  }

} // namespace capture
