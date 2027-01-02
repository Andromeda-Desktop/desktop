#include "page_pictures.h"

#include "app/app_loop.h"
#include "app/app_window.h"
#include "core/log.h"
#include "render/core/renderer.h"
#include "render/core/texture_manager.h"
#include "render/render_context.h"

#include <algorithm>

namespace viewer {

  namespace {
    constexpr Logger kLog("viewer");
    constexpr std::uint32_t kMaxHeight = 4096;
    constexpr int kInFlight = 2; // one is drawn while the next waits
  } // namespace

  PagePictures::~PagePictures() {
    start(nullptr, 0);
    if (!m_dropped.empty() && m_loop.renderContext().glReady()) { // else they went with their GL context
      for (TextureHandle& texture : m_dropped) {
        m_loop.renderContext().textureManager().unload(texture);
      }
    }
  }

  void PagePictures::drop(Slot& slot) {
    if (slot.texture.valid()) {
      m_dropped.push_back(slot.texture);
    }
    slot = {};
  }

  void PagePictures::unloadDropped(Renderer& renderer) {
    for (TextureHandle& texture : m_dropped) {
      renderer.textureManager().unload(texture);
    }
    m_dropped.clear();
  }

  void PagePictures::start(preview::HelperClient* helper, std::size_t count) {
    m_epoch = std::make_shared<int>(0);
    m_inFlight = 0;
    m_queue.clear();
    std::ranges::for_each(m_slots, [this](Slot& slot) { drop(slot); });
    m_slots.assign(count, {});
    m_uploads.clear();
    m_again.stop();
    m_helper = helper;
  }

  void PagePictures::want(const std::vector<std::size_t>& pages, std::uint32_t width) {
    std::vector<bool> kept(m_slots.size(), false);
    m_width = std::max(1U, width);
    m_queue.clear();
    for (const std::size_t page : pages) {
      if (page < m_slots.size()) {
        kept[page] = true;
        m_queue.push_back(page);
      }
    }
    for (std::size_t i = 0; i < m_slots.size(); ++i) {
      if (!kept[i]) {
        drop(m_slots[i]);
      }
    }
    pump();
  }

  void PagePictures::pump() {
    while (m_helper != nullptr && m_inFlight < kInFlight && !m_queue.empty()) {
      const std::size_t page = m_queue.front();
      m_queue.erase(m_queue.begin());
      if (page >= m_slots.size() || m_slots[page].drawn == m_width) {
        continue;
      }
      m_slots[page].drawn = m_width;
      m_slots[page].coming = true;
      ++m_inFlight;
      m_helper->request({.op = preview::op::Render, .a = static_cast<std::uint32_t>(page), .b = m_width, .c = kMaxHeight},
                        [this, page, width = m_width, epoch = std::weak_ptr<int>(m_epoch)](const preview::HelperReply& reply) {
                          if (epoch.expired()) {
                            return;
                          }
                          --m_inFlight;
                          if (reply.msg.op == 0) {
                            m_helper = nullptr; // it is gone, or going
                            return;
                          }
                          const auto& m = reply.msg;
                          // Untrusted sizes: rows must fit the stride and the mapping.
                          const bool valid = m.op == preview::op::Page && reply.data != nullptr && m.b > 0 && m.c > 0 && m.b <= width &&
                                             m.c <= kMaxHeight && m.b <= m.d / 4 &&
                                             static_cast<std::uint64_t>(m.d) * m.c <= reply.data->bytes().size();
                          // Asked for again since, at another size or after a change: that one comes.
                          if (valid && page < m_slots.size() && m_slots[page].drawn == width) {
                            Slot& slot = m_slots[page];
                            slot.coming = false;
                            m_uploads.clear(page);
                            slot.pixels = reply.data;
                            slot.width = m.b;
                            slot.height = m.c;
                            slot.stride = m.d;
                            if (landed) {
                              landed(page);
                            }
                          }
                          if (!epoch.expired()) {
                            pump();
                          }
                        });
    }
  }

  TextureHandle PagePictures::texture(Renderer& renderer, std::size_t page) {
    unloadDropped(renderer);
    if (page >= m_slots.size()) {
      return {};
    }
    Slot& slot = m_slots[page];
    if (slot.texture.valid() && slot.texture.generation != renderer.textureManager().generation()) {
      slot.texture = {}; // it went with its GL context
      if (slot.pixels == nullptr && !slot.coming) {
        slot = {};
      }
    }
    const auto now = std::chrono::steady_clock::now();
    if (slot.pixels != nullptr && m_uploads.due(page, now)) {
      const auto bytes = slot.pixels->bytes();
      const TextureHandle next = renderer.textureManager().loadFromRaw(bytes.data(), bytes.size(), static_cast<int>(slot.width),
                                                                       static_cast<int>(slot.height), static_cast<int>(slot.stride),
                                                                       PixmapFormat::BGRA);
      if (next.valid()) {
        if (slot.texture.valid()) {
          m_dropped.push_back(slot.texture); // a node may still show it in this frame
        }
        slot.texture = next;
        slot.pixels.reset();
        m_uploads.clear(page);
      } else { // it keeps the one it has
        kLog.warn("the small picture of page {} could not be put on the graphics card", page + 1);
        (void)m_uploads.failed(page, now);
        if (const auto wait = m_uploads.wait(now)) {
          m_again.start(*wait, [this] { retry(); });
        }
      }
    }
    return slot.texture;
  }

  void PagePictures::retry() {
    for (std::size_t page = 0; page < m_slots.size(); ++page) {
      if (m_slots[page].pixels != nullptr && landed && m_uploads.due(page, std::chrono::steady_clock::now())) {
        landed(page);
      }
    }
    const auto now = std::chrono::steady_clock::now();
    m_uploads.forgetDue(now);
    if (const auto wait = m_uploads.wait(now)) {
      m_again.start(*wait, [this] { retry(); });
    }
  }

  void PagePictures::lend(std::size_t page, TextureHandle texture) {
    if (page < m_slots.size() && !m_slots[page].texture.valid()) {
      m_slots[page].texture = texture;
    } else if (texture.valid()) {
      m_dropped.push_back(texture);
    }
  }

  TextureHandle PagePictures::take(std::size_t page) {
    return page < m_slots.size() ? std::exchange(m_slots[page], {}).texture : TextureHandle{};
  }

  void PagePictures::stale(std::size_t page) {
    if (page < m_slots.size()) {
      m_slots[page].drawn = 0;
    }
  }

  void PagePictures::forget(std::size_t page) {
    if (page < m_slots.size()) {
      drop(m_slots[page]);
    }
  }

  void PagePictures::moved(const std::vector<std::uint32_t>& was) {
    m_epoch = std::make_shared<int>(0); // what is under way was asked for by its old number
    m_inFlight = 0;
    m_queue.clear();
    std::vector<Slot> slots(was.size());
    for (std::size_t i = 0; i < was.size(); ++i) {
      if (was[i] < m_slots.size()) {
        slots[i] = std::exchange(m_slots[was[i]], {});
        if (std::exchange(slots[i].coming, false)) {
          slots[i].drawn = 0;
        }
      }
    }
    std::ranges::for_each(m_slots, [this](Slot& slot) { drop(slot); });
    m_slots = std::move(slots);
    m_uploads.clear(); // they go by the old numbers
  }

} // namespace viewer
