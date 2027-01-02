#pragma once

#include "helper_client.h"
#include "render/core/texture_handle.h"
#include "core/timer_manager.h"
#include "upload_retry.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

class AppLoop;
class AppWindow;
class Renderer;

namespace viewer {

  // Small pictures of the pages of one document, drawn by its helper as they are wanted.
  class PagePictures {
  public:
    PagePictures(AppLoop& loop, AppWindow& window) : m_loop(loop), m_window(window) {}
    ~PagePictures();
    PagePictures(const PagePictures&) = delete;
    PagePictures& operator=(const PagePictures&) = delete;

    std::function<void(std::size_t page)> landed; // a new picture is there
    // Another document, or none; what was asked for before is dropped when it comes.
    void start(preview::HelperClient* helper, std::size_t count);
    [[nodiscard]] std::size_t count() const noexcept { return m_slots.size(); }
    // These pages, the most needed first, `width` device px wide; pictures of the others go.
    void want(const std::vector<std::size_t>& pages, std::uint32_t width);
    // The picture, of before the last change while a new one is drawn.
    [[nodiscard]] TextureHandle texture(Renderer& renderer, std::size_t page);
    // One drawn elsewhere, smaller or larger, until its own comes; it is this one's from now on.
    void lend(std::size_t page, TextureHandle texture);
    // The picture of a page, which is the caller's from now on; the slot is empty then.
    [[nodiscard]] TextureHandle take(std::size_t page);
    void stale(std::size_t page);
    void forget(std::size_t page);
    // Page i is the one that was at was[i]; UINT32_MAX: a new one.
    void moved(const std::vector<std::uint32_t>& was);

  private:
    struct Slot {
      std::shared_ptr<preview::MappedFd> pixels; // until it is uploaded
      std::uint32_t width = 0;
      std::uint32_t height = 0;
      std::uint32_t stride = 0;
      std::uint32_t drawn = 0; // the width asked for; 0: none, or not of the page as it is now
      bool coming = false;
      TextureHandle texture;
    };
    void pump();
    void drop(Slot& slot);
    void unloadDropped(Renderer& renderer);
    void retry();

    AppLoop& m_loop;
    AppWindow& m_window;
    preview::HelperClient* m_helper = nullptr;
    std::vector<Slot> m_slots;
    std::vector<std::size_t> m_queue;
    std::uint32_t m_width = 0;
    int m_inFlight = 0;
    std::vector<TextureHandle> m_dropped;
    UploadRetry m_uploads; // by page
    Timer m_again;
    std::shared_ptr<int> m_epoch = std::make_shared<int>(0); // a new one drops the replies under way
  };

} // namespace viewer
