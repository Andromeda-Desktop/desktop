#include "viewer_window.h"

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
        dispatch_async(dispatch_get_main_queue(), ^{
          if (alive.expired() || generation != m_generation) {
            return;
          }
          m_helper = preview::openMacDocument(bytes, [this, generation](std::optional<preview::DocumentInfo> info) {
            if (generation != m_generation) {
              return;
            }
            if (!info) {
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
              if (!m_helper->render(0, static_cast<unsigned>(info->width), ready)) {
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
            kLog.info("opened pdf {} pages", m_model.pageCount());
            rebuild();
          });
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
      if (!frame || frame->format != preview::DocumentFrame::Format::OpaqueBgra) {
        m_jobs.clear();
        dropHelper();
        fail(i18n::tr("viewer.errors.file-open"));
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
    if (!m_helper->render(page, raster, ready)) {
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
                           std::optional<preview::DocumentMatch> match) {
      if (generation != m_generation) {
        return;
      }
      if (m_search.current(search)) {
        if (!match) {
          m_scanPending = false;
          m_jobs.clear();
          dropHelper();
          fail(i18n::tr("viewer.errors.file-open"));
          return;
        }
        std::vector<RectF> hits;
        if (!match->text.empty()) {
          hits.push_back({static_cast<float>(match->x), static_cast<float>(match->y),
                          static_cast<float>(match->x + match->width), static_cast<float>(match->y + match->height)});
          m_snippets[page << 32] = std::move(match->text);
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
    if (!m_helper->firstMatch(*page, m_searchText, found)) {
      found(std::nullopt);
    }
  }

} // namespace viewer
