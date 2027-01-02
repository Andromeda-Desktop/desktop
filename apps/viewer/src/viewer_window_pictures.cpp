#include "app/app_window.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "pages_view.h"
#include "render/core/renderer.h"
#include "render/core/texture_manager.h"
#include "tokens/page.h"
#include "ui/style.h"
#include "ui/controls/image.h"
#include "ui/palette.h"
#include "viewer_window.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <numbers>
#include <string>
#include <utility>
#include <vector>

// The pictures of the pages: what stands in for one that is not drawn yet, and how a page goes over to a new one.

namespace viewer {

  namespace {
    constexpr Logger kLog("viewer");
    constexpr std::uint32_t kSmallWidth = 320;
    constexpr std::size_t kSmallKept = 32;
  } // namespace

  void ViewerWindow::releasePage(std::vector<Page>& cache, std::size_t page) {
    const Picture small = std::exchange(cache[page].small, {});
    dropPage(cache[page]);
    cache[page].small = small;
    m_uploads.clear(&cache == &m_pages ? page : thumbKey(page));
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
    const auto there = [&](const auto& picture) {
      return picture.texture.valid() && picture.texture.generation == renderer.textureManager().generation();
    };
    const auto small = [&](const Page& picture) { return Picture{.texture = picture.texture, .turn = picture.turn}; };
    const Picture shown = there(own) ? small(own) : there(own.small) ? own.small : small(other);
    const bool alive = there(shown);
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

  void ViewerWindow::dropSmall(Page& page) {
    if (page.small.texture.valid()) {
      m_dropped.push_back(page.small.texture);
    }
    page.small = {};
  }

  void ViewerWindow::keepSmall(std::size_t page) {
    Page& slot = m_pages[page];
    if (slot.pixels == nullptr) {
      return;
    }
    // Each pixel the mean of a square of them.
    const std::uint32_t step = std::max(1U, slot.width / kSmallWidth);
    const std::uint32_t width = std::max(1U, slot.width / step);
    const std::uint32_t height = std::max(1U, slot.height / step);
    std::vector<std::uint8_t> small(static_cast<std::size_t>(width) * height * 4);
    const auto from = slot.pixels->bytes();
    for (std::uint32_t y = 0; y < height; ++y) {
      for (std::uint32_t x = 0; x < width; ++x) {
        std::array<std::uint32_t, 4> sum{};
        std::uint32_t count = 0;
        for (std::uint32_t row = y * step; row < std::min((y + 1) * step, slot.height); ++row) {
          const std::uint8_t* px = from.data() + static_cast<std::size_t>(row) * slot.stride + static_cast<std::size_t>(x) * step * 4;
          for (std::uint32_t n = 0; n < std::min(step, slot.width - x * step); ++n, px += 4, ++count) {
            for (std::size_t part = 0; part < 4; ++part) {
              sum[part] += px[part];
            }
          }
        }
        for (std::size_t part = 0; part < 4; ++part) {
          small[(static_cast<std::size_t>(y) * width + x) * 4 + part] = static_cast<std::uint8_t>(sum[part] / count);
        }
      }
    }
    m_window.updateInPlace([&](Renderer& renderer) {
      const TextureHandle texture = renderer.textureManager().loadFromRaw(small.data(), small.size(), static_cast<int>(width),
                                                                         static_cast<int>(height), static_cast<int>(width * 4), PixmapFormat::BGRA);
      if (!texture.valid()) {
        return;
      }
      dropSmall(slot);
      slot.small = {.texture = texture, .turn = slot.nextTurn, .age = m_renderOrdinal};
      dressPage(renderer, page);
      const auto kept = [](const Page& one) { return one.small.texture.valid(); };
      if (std::ranges::count_if(m_pages, kept) > static_cast<std::ptrdiff_t>(kSmallKept)) {
        const auto oldest = std::ranges::min_element(m_pages, {}, [&](const Page& one) { return kept(one) ? one.small.age : ~std::uint64_t{0}; });
        dropSmall(*oldest);
        dressPage(renderer, static_cast<std::size_t>(oldest - m_pages.begin()));
      }
    });
  }

  TextureHandle ViewerWindow::pictureOf(std::size_t page) {
    if (page >= m_pages.size()) {
      return {};
    }
    const int turn = m_model.turns().of(page);
    const Page& own = m_pages[page];
    const Page& thumb = m_thumbs[page];
    return own.texture.valid() && own.turn == turn               ? own.texture
        : own.small.texture.valid() && own.small.turn == turn    ? own.small.texture
        : thumb.texture.valid() && thumb.turn == turn            ? thumb.texture
                                                                 : TextureHandle{};
  }

  void ViewerWindow::unloadDropped(Renderer& renderer) {
    if (m_flow && !m_dropped.empty()) {
      m_flow->giveBack(renderer, m_dropped); // it may show one of them
    }
    for (TextureHandle& texture : m_dropped) {
      renderer.textureManager().unload(texture);
    }
    m_dropped.clear();
  }

  bool ViewerWindow::lostPicture(Renderer& renderer, Page& page) {
    const std::uint64_t generation = renderer.textureManager().generation();
    bool lost = false;
    for (TextureHandle* texture : {&page.texture, &page.next}) {
      if (texture->valid() && texture->generation != generation) {
        *texture = {};
        lost = true;
      }
    }
    if (page.small.texture.valid() && page.small.texture.generation != generation) {
      page.small = {};
    }
    return lost && page.pixels == nullptr && !page.next.valid();
  }

  bool ViewerWindow::stagePicture(Renderer& renderer, Page& page) {
    if (page.pixels == nullptr) {
      return true;
    }
    const auto bytes = page.pixels->bytes();
    const TextureHandle next = renderer.textureManager().loadFromRaw(bytes.data(), bytes.size(), static_cast<int>(page.width),
                                                                     static_cast<int>(page.height), static_cast<int>(page.stride),
                                                                     PixmapFormat::BGRA);
    if (!next.valid()) {
      return false; // the pixels stay for the next time
    }
    page.next = next;
    page.pixels.reset();
    return true;
  }

  void ViewerWindow::wearPicture(Page& page) {
    if (!page.next.valid()) {
      return;
    }
    if (page.texture.valid()) {
      m_dropped.push_back(page.texture);
    }
    page.texture = std::exchange(page.next, {});
    page.turn = page.nextTurn;
  }

  void ViewerWindow::freshenPicture(Renderer& renderer, Page& page, UploadRetry::Key key) {
    if (page.pixels != nullptr && m_uploads.due(key, std::chrono::steady_clock::now())) {
      if (stagePicture(renderer, page)) {
        m_uploads.clear(key);
      } else {
        uploadFailed(key);
      }
    }
    wearPicture(page);
  }

  bool ViewerWindow::stageTile(Renderer& renderer, Tile& tile) { return stagePicture(renderer, tile.px); }

  void ViewerWindow::wearTile(Renderer& renderer, Tile& tile) {
    wearPicture(tile.px);
    if (!tile.px.texture.valid() || tile.page >= m_tileLayers.size() || m_tileLayers[tile.page] == nullptr) {
      return;
    }
    if (tile.node == nullptr) {
      tile.node = placeTile(tile);
    }
    tile.node->setExternalTexture(renderer, tile.px.texture);
  }

  void ViewerWindow::uploadFailed(UploadRetry::Key key) {
    const auto now = std::chrono::steady_clock::now();
    const bool again = m_uploads.failed(key, now);
    const std::string what = key == kPhotoKey ? "the image" : std::format("page {}{}", (key & 0xFFFFFFFFU) + 1, key >> 32U != 0 ? ", small," : "");
    kLog.warn("{} could not be put on the graphics card; what was there stays{}", what, again ? ", and it is tried again" : "");
    if (const auto wait = m_uploads.wait(now)) {
      m_uploadAgain.start(*wait, [this] { retryUploads(); });
    }
  }

  void ViewerWindow::retryUploads() {
    for (const std::size_t page : std::vector(m_swaps.begin(), m_swaps.end())) {
      finishSwap(page);
    }
    for (std::size_t i = 0; i < m_pages.size(); ++i) {
      if (m_pages[i].pixels != nullptr && !m_swaps.contains(i)) {
        showRender(m_pages, i);
      }
      if (m_thumbs[i].pixels != nullptr) {
        showRender(m_thumbs, i);
      }
    }
    for (auto& [key, tile] : m_tiles) {
      if (tile.px.pixels != nullptr && !m_swaps.contains(tile.page)) {
        showTile(tile);
      }
    }
    if (m_mode == Mode::Image && m_photoNode != nullptr && !m_photo.pixels.bytes.empty()) {
      m_window.updateInPlace([this](Renderer& renderer) {
        unloadDropped(renderer);
        m_photoNode->setExternalTexture(renderer, photoTexture(renderer));
      });
    }
    pump();
    const auto now = std::chrono::steady_clock::now();
    m_uploads.forgetDue(now);
    if (const auto wait = m_uploads.wait(now)) {
      m_uploadAgain.start(*wait, [this] { retryUploads(); });
    }
  }

  void ViewerWindow::requestSoon() {
    if (std::exchange(m_requestsSoon, true)) {
      return;
    }
    DeferredCall::callLaterIfAlive(m_alive, [this] {
      m_requestsSoon = false;
      requestVisiblePages();
      requestThumbs();
    });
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
    if (!m_uploads.due(page, std::chrono::steady_clock::now())) {
      return;
    }
    // All of it is on the graphics card before any of it is shown.
    bool worn = page >= m_pageImages.size() || m_pageImages[page] == nullptr; // the next build takes it
    bool staged = true;
    if (!worn) {
      m_window.updateInPlace([&](Renderer& renderer) {
        unloadDropped(renderer);
        staged = stagePicture(renderer, m_pages[page]);
        for (auto& [key, tile] : m_tiles) {
          staged = staged && (tile.page != page || stageTile(renderer, tile));
        }
        if (!staged) {
          return;
        }
        wearPicture(m_pages[page]);
        dressPage(renderer, page);
        for (auto& [key, tile] : m_tiles) {
          if (tile.page == page) {
            wearTile(renderer, tile);
          }
        }
        worn = true;
      });
    }
    if (!staged) {
      uploadFailed(page);
    }
    if (!worn) {
      return; // what was there stays, its tiles and its ink with it
    }
    m_uploads.clear(page);
    m_swaps.erase(page);
    if (m_wordEdit) {
      m_wordEdit->arrived();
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
          now[i].texture = std::exchange(old[i].texture, {});
          now[i].turn = old[i].turn;
        }
        dropPage(old[i]);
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
