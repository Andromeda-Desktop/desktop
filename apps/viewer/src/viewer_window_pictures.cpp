#include "app/app_window.h"
#include "pages_view.h"
#include "render/core/renderer.h"
#include "render/core/texture_manager.h"
#include "tokens/page.h"
#include "ui/style.h"
#include "ui/controls/image.h"
#include "ui/palette.h"
#include "viewer_window.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

// The pictures of the pages: what stands in for one that is not drawn yet, and how a page goes over to a new one.

namespace viewer {

  void ViewerWindow::releasePage(std::vector<Page>& cache, std::size_t page) {
    dropPage(cache[page]);
    m_window.updateInPlace([&](Renderer& renderer) { dressPage(renderer, page); });
  }

  void ViewerWindow::dressPage(Renderer& renderer, std::size_t page) {
    dressImage(renderer, page < m_pageImages.size() ? m_pageImages[page] : nullptr, page, m_pages[page], m_thumbs[page]);
    dressImage(renderer, page < m_thumbImages.size() ? m_thumbImages[page] : nullptr, page, m_thumbs[page],
               m_thumbs[page]); // the page itself, made this small, would flicker
  }

  void ViewerWindow::dressImage(Renderer& renderer, Image* image, std::size_t page, const Page& own, const Page& other) const {
    if (image == nullptr || image->parent() == nullptr) {
      return;
    }
    const Page& shown = own.texture.valid() ? own : other;
    const bool alive = shown.texture.valid() && shown.texture.generation == renderer.textureManager().generation();
    image->setExternalTexture(renderer, alive ? shown.texture : TextureHandle{});
    // One that was drawn before the page was turned goes round with it.
    const int quarters = alive ? (m_model.turns().of(page) - shown.turn) & 3 : 0;
    const float w = image->parent()->width();
    const float h = image->parent()->height();
    const float iw = quarters % 2 == 0 ? w : h;
    const float ih = quarters % 2 == 0 ? h : w;
    image->setSize(iw, ih);
    image->setPosition((w - iw) / 2.0F, (h - ih) / 2.0F);
    image->setRotation(static_cast<float>(quarters) * std::numbers::pi_v<float> / 2.0F);
  }

  void ViewerWindow::arrivedFor(std::size_t page) {
    if (const auto it = m_coming.find(page); it != m_coming.end() && --it->second <= 0) {
      m_coming.erase(it);
    }
  }

  void ViewerWindow::finishSwap(std::size_t page) {
    if (!m_swaps.contains(page) || page >= m_pages.size() || m_coming.contains(page)
        || std::ranges::any_of(m_jobs, [page](const Job& job) {
             return job.page == page && job.need != Job::Need::TileNear && job.need != Job::Need::Thumb;
           })) {
      return;
    }
    m_swaps.erase(page);
    showRender(m_pages, page);
    for (auto& [key, tile] : m_tiles) {
      if (tile.page == page && tile.px.pixels != nullptr) {
        showTile(tile);
      }
    }
    dropOldTiles(page);
    // What was drawn after the helper took the ink has it.
    const auto at = m_drawnAt.find(page);
    if (at != m_drawnAt.end()
        && std::erase_if(m_pendingInk, [&](const PendingInk& ink) { return ink.page == page && ink.shownAfter && *ink.shownAfter < at->second; }) > 0) {
      fillMarks(page);
    }
  }

  void ViewerWindow::dropOldTiles(std::optional<std::size_t> page) {
    std::erase_if(m_oldTiles, [&](Tile& tile) {
      if (page && tile.page != *page) {
        return false;
      }
      dropTile(tile);
      return true;
    });
  }

  void ViewerWindow::lendThumbs() {
    for (std::size_t i = 0; i < m_thumbs.size(); ++i) {
      if (m_thumbs[i].texture.valid() && m_thumbs[i].turn == 0) {
        m_pagesView->pictures().lend(i, std::exchange(m_thumbs[i], {}).texture);
      }
    }
  }

  void ViewerWindow::takeThumbs() {
    for (std::size_t i = 0; m_pagesView && i < m_thumbs.size(); ++i) {
      if (!m_thumbs[i].texture.valid()) {
        m_thumbs[i] = {};
        m_thumbs[i].texture = m_pagesView->pictures().take(i);
      }
    }
  }

  void ViewerWindow::keepBefore() {
    Before before{.pages = std::exchange(m_pages, {}), .thumbs = std::exchange(m_thumbs, {}), .shapes = {}};
    for (std::size_t i = 0; i < before.pages.size(); ++i) {
      const RectF box = m_model.pageBox(i);
      const float shape = (box.x1 - box.x0) / std::max(1.0F, box.y1 - box.y0);
      before.shapes.push_back(m_model.turns().of(i) % 2 == 0 ? shape : 1.0F / std::max(0.01F, shape));
    }
    m_before = std::move(before);
  }

  void ViewerWindow::wearBefore() {
    if (!m_before) {
      return;
    }
    const Before before = *std::exchange(m_before, std::nullopt);
    const auto wear = [&](std::vector<Page> old, std::vector<Page>& now) {
      for (std::size_t i = 0; i < old.size(); ++i) {
        const PageSize size = i < now.size() ? m_model.pageSize(i) : PageSize{};
        if (i < now.size() && std::abs(before.shapes[i] - size.width / std::max(1.0F, size.height)) < 0.01F) {
          now[i].texture = old[i].texture;
          now[i].turn = old[i].turn;
        } else {
          dropPage(old[i]);
        }
      }
    };
    wear(before.pages, m_pages);
    wear(before.thumbs, m_thumbs);
  }

  void ViewerWindow::keepPlace(float viewHeight, const std::function<void()>& apply) {
    const float zoom = m_model.zoom();
    const bool placed = m_scrollOffset > 0.0F && !m_restorePage && !flows() && m_model.pageCount() > 0 && zoom > 0.0F;
    const float middle = std::max(0.0F, viewHeight / 2.0F - Tokens::componentPagePadding * m_window.uiScale());
    const std::size_t page = placed ? m_model.pageAt(m_scrollOffset + middle) : 0;
    const float down = placed ? (m_scrollOffset + middle - m_model.pageBox(page).y0) / zoom : 0.0F;
    apply();
    if (placed && m_model.zoom() != zoom) {
      m_scrollOffset = std::max(0.0F, m_model.pageBox(page).y0 + down * m_model.zoom() - middle);
    }
  }

} // namespace viewer
