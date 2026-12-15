#include "viewer_window.h"

#include "core/deferred_call.h"
#include "core/log.h"
#include "files/document_snapshot_macos.h"
#include "i18n/i18n.h"
#include "macos/document_client.h"
#include "macos/document_service.h"

#include <algorithm>
#include <cmath>

namespace viewer {

  namespace {
    constexpr Logger kLog("viewer.native");

    // Main-queue XPC replies can run inside AppKit's blocking event wait. Deliver UI work via libdesk's
    // wake fd so drawing does not wait for the next pointer event or timer. A tab may close in between.
    template <class Callback>
    auto onViewerLoop(std::weak_ptr<const void> alive, Callback apply) {
      return [alive, apply](auto result) {
        DeferredCall::callLaterIfAlive(alive, [apply, result = std::move(result)]() mutable {
          apply(std::move(result));
        });
      };
    }
  }

  void ViewerWindow::openSelectedFile() {
    m_mode = Mode::Loading;
    m_scanPending = false;
    const auto generation = m_generation;
    const auto alive = std::weak_ptr<bool>(m_alive);
    NSURL* url = [NSURL fileURLWithFileSystemRepresentation:m_path.c_str() isDirectory:NO relativeToURL:nil];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
      @autoreleasepool {
        NSData* bytes = DeskReadDocumentSnapshot(url, DeskDocumentMaxBytes);
        DeferredCall::callLaterIfAlive(alive, [this, generation, bytes] {
          if (generation != m_generation) {
            return;
          }
          const auto opened = [this, generation](std::optional<preview::DocumentInfo> info) {
            if (generation != m_generation) {
              return;
            }
            if (!info) {
              dropHelper();
              fail(i18n::tr("viewer.errors.unsupported"));
              return;
            }
            if (info->kind == preview::DocumentInfo::Kind::Image) {
              const auto ready = [this, generation](std::optional<preview::DocumentFrame> frame) {
                if (generation != m_generation) {
                  return;
                }
                m_helper.reset();
                if (!frame || frame->format != preview::DocumentFrame::Format::StraightRgba) {
                  fail(i18n::tr("viewer.errors.image-open"));
                  return;
                }
                m_image = std::move(frame->pixels);
                m_mode = Mode::Image;
                kLog.info("opened image {}x{}", m_image.width, m_image.height);
                rebuild();
              };
              if (!m_helper->render(0, static_cast<unsigned>(info->width), onViewerLoop(m_alive, ready))) {
                ready(std::nullopt);
              }
              return;
            }
            m_model.reset(info->pages, static_cast<float>(info->width), static_cast<float>(info->height));
            m_pages.assign(m_model.pageCount(), {});
            m_thumbs.assign(m_model.pageCount(), {});
            m_links.assign(m_model.pageCount(), {});
            m_outline.clear();
            m_mode = Mode::Pdf;
            restoreViewState();
            kLog.info("opened pdf {} pages", m_model.pageCount());
            rebuild();
          };
          m_helper = preview::openMacDocument(bytes, onViewerLoop(m_alive, opened));
          if (!m_helper) {
            fail(i18n::tr("viewer.errors.file-open"));
          }
        });
      }
    });
  }

  void ViewerWindow::requestRender(std::vector<Page>& cache, std::size_t page, std::uint32_t width) {
    const RectF box = m_model.pageBox(page);
    const auto maxWidth = static_cast<unsigned>(std::floor(DeskDocumentMaxSide * (box.x1 - box.x0) / (box.y1 - box.y0)));
    const unsigned raster = std::min({width, maxWidth, static_cast<unsigned>(DeskDocumentMaxSide)});
    cache[page].requestedWidth = width;
    takeJob();
    const auto ready = [this, &cache, page, width, generation = m_generation](std::optional<preview::DocumentFrame> frame) {
      if (generation != m_generation) {
        return;
      }
      endJob();
      if (!m_helper || !m_helper->connected()) {
        m_jobs.clear();
        dropHelper();
        fail(i18n::tr("viewer.errors.file-open"));
        return;
      }
      if (!frame || frame->format != preview::DocumentFrame::Format::OpaqueBgra) {
        kLog.warn("page {} did not render", page + 1);
        if (page < cache.size() && cache[page].requestedWidth == width) {
          cache[page].requestedWidth = 0;
        }
        pump();
        return;
      }
      if (page < cache.size() && cache[page].requestedWidth == width) {
        Page& slot = cache[page];
        slot.pixels = std::move(frame->pixels.owner);
        slot.bytes = frame->pixels.bytes;
        slot.width = frame->pixels.width;
        slot.height = frame->pixels.height;
        slot.stride = frame->pixels.stride;
        showRender(cache, page);
        if (&cache == &m_pages) {
          kLog.debug("rendered page {} {}x{}", page + 1, slot.width, slot.height);
        }
      }
      pump();
    };
    if (!m_helper->render(page, raster, onViewerLoop(m_alive, ready))) {
      ready(std::nullopt);
    }
  }

  void ViewerWindow::scanNext() {
    const auto page = m_model.nextPageToScan();
    if (!page || !m_helper || m_scanPending || m_inFlight || !m_jobs.empty()) {
      return;
    }
    m_scanPending = true;
    const auto found = [this, page = *page, generation = m_generation, search = m_search.ticket()](
                           std::optional<std::vector<preview::DocumentMatch>> matches) {
      if (generation != m_generation) {
        return;
      }
      if (m_search.current(search)) {
        if (!matches && (!m_helper || !m_helper->connected())) {
          m_scanPending = false;
          m_jobs.clear();
          dropHelper();
          fail(i18n::tr("viewer.errors.file-open"));
          return;
        }
        if (!matches) {
          kLog.warn("page {} could not be searched", page + 1);
        }
        std::vector<RectF> hits;
        for (auto& match : matches.value_or(std::vector<preview::DocumentMatch>{})) {
          m_snippets[page << 32 | hits.size()] = std::move(match.text);
          hits.push_back({static_cast<float>(match.x), static_cast<float>(match.y),
                          static_cast<float>(match.x + match.width), static_cast<float>(match.y + match.height)});
        }
        const bool first = m_model.hitCount() == 0 && !hits.empty();
        m_model.setHits(page, std::move(hits));
        if (first && m_model.nextHit(currentPage())) {
          showCurrentHit();
        }
        refreshMarks();
      }
      m_scanPending = false;
      pump();
    };
    if (!m_helper->matches(*page, m_searchText, onViewerLoop(m_alive, found))) {
      found(std::nullopt);
    }
  }

} // namespace viewer
