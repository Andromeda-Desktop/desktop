#include "viewer_window.h"

#include "app/app_window.h"
#include "chapters_view.h"
#include "comparison.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "notes_view.h"
#include "tokens/page.h"
#include "ui/controls/button.h"
#include "ui/controls/scroll_view.h"
#include "ui/style.h"

#include <algorithm>
#include <cstring>
#include <unistd.h>

// Changes to the open document: the helper makes them and holds the history, this side draws again what changed.
namespace viewer {

  namespace {
    constexpr Logger kLog("viewer");
  }

  void ViewerWindow::change(const Change& change, std::function<void(std::uint32_t)> done, std::function<void(std::uint32_t)> refused) {
    if (m_lost) {
      changeLater(change);
      return;
    }
    if (!m_helper) {
      return;
    }
    const std::uint32_t op = change.msg.op;
    auto answered = [this, op, made = change.made, page = change.msg.a, kind = change.msg.b, done = std::move(done), refused = std::move(refused),
                     generation = m_generation](const preview::HelperReply& reply) {
      if (generation != m_generation) {
        return;
      }
      --m_changing;
      if (reply.msg.op != preview::op::EditReply) {
        kLog.warn("change {} refused: {}", op, reply.msg.op == preview::op::Error ? reply.msg.a : 0);
        updateTitle();
        if (refused) {
          refused(reply.msg.op == preview::op::Error ? reply.msg.a : 0);
        }
        return;
      }
      const bool history = op == preview::op::Undo || op == preview::op::Redo;
      const std::size_t depth = reply.msg.c;
      if (!history && depth != m_depth) {
        // What was undone before this is gone, and with it the state a file has when that was further on.
        const auto drop = [depth](std::optional<std::size_t>& kept) {
          if (kept && *kept >= depth) {
            kept.reset();
          }
        };
        drop(m_savedDepth);
        drop(m_copiedDepth);
        std::erase_if(m_heldDepths, [&](const auto& held) {
          const auto one = held.lock();
          if (one) {
            drop(*one);
          }
          return !one;
        });
      }
      // What was taken back can come again until another change is made.
      if (!history && (depth != m_depth || reply.msg.a > 0)) {
        m_lastDepth = depth;
      }
      m_depth = depth;
      keepUnsaved();
      std::vector<std::size_t> pages;
      std::vector<std::uint32_t> was;
      if (reply.data != nullptr) {
        const auto bytes = reply.data->bytes();
        if (reply.msg.d > 0 && bytes.size() / 4 >= static_cast<std::size_t>(reply.msg.a) + reply.msg.d) {
          was.resize(reply.msg.d);
          std::memcpy(was.data(), bytes.data() + static_cast<std::size_t>(reply.msg.a) * 4, was.size() * 4);
        }
        const std::size_t all = was.empty() ? m_pages.size() : was.size();
        for (std::size_t i = 0; i < std::min<std::size_t>(reply.msg.a, bytes.size() / 4); ++i) {
          std::uint32_t page = 0;
          std::memcpy(&page, bytes.data() + i * 4, 4);
          if (page < all) {
            pages.push_back(page);
          }
        }
      }
      if (made) {
        const auto bytes = reply.data != nullptr ? reply.data->bytes() : std::span<const std::uint8_t>{};
        made(bytes.subspan(std::min<std::size_t>(bytes.size(), static_cast<std::size_t>(reply.msg.a) * 4)));
        updateTitle();
        return;
      }
      if (m_edit) {
        m_edit->changed();
      }
      if (m_wordEdit) {
        m_wordEdit->changed();
      }
      kLog.info("change {} on {} pages, {} in the document", op, pages.size(), depth);
      if (op == preview::op::AnnotAdd) {
        kLog.info("annotated page {} kind {}", page + 1, kind);
      }
      if (op == preview::op::AnnotColor) {
        kLog.info("mark {} has another colour", kind);
      }
      if (done) {
        done(reply.msg.b); // before the pages are asked for: what it keeps drawn goes with their next picture
      }
      if (m_notes) {
        m_notes->changed();
      }
      if (m_aloud && was.empty()) {
        m_aloud->forgetPages();
      }
      if (m_flow) {
        if (was.empty() && !history && (op == preview::op::AnnotAdd || op == preview::op::AnnotRemove || op == preview::op::AnnotColor)) {
          if (flows()) {
            for (const std::size_t of : pages) {
              m_marks[of].stale = true;
              requestMarks(of);
            }
          }
        } else {
          m_flow->changed();
        }
      }
      if (m_chapters && history && was.empty()) {
        m_chapters->ask();
      }
      if (m_hideView) {
        m_hideView->changed();
        if (hiding()) {
          m_hideView->start();
        }
      }
      if (m_scans && !was.empty()) {
        m_scans->pagesMoved(was);
      }
      if (!was.empty()) {
        pagesMoved(was, pages);
      } else {
        for (const std::size_t page : pages) {
          rerenderPage(page);
          askLinks(page);
        }
        if (arranging()) {
          m_pagesView->moved({}, pages, {});
        }
      }
      if (history && !pages.empty() && m_scroll != nullptr) {
        // Undo shows what it changed.
        const float top = m_scroll->scrollOffset();
        const auto [first, last] = m_model.visiblePages(top, top + m_scroll->height());
        if (std::ranges::none_of(pages, [&](std::size_t page) { return page >= first && page <= last; })) {
          goToPage(pages.front());
        }
      }
      if (!m_fields.empty() || history || op == preview::op::FieldsMake) {
        requestFields();
      }
      if (was.empty()) {
        placesChanged(pages);
      } else {
        forgetPlaces();
        lookForPlaces();
      }
      if (!m_seals.empty()) {
        requestSeals();
      }
      if (m_unsure && m_unsure->depth != m_depth) {
        endPlaces();
      }
      if (m_comparison != nullptr) {
        wordOf(m_tool) == Word::Read ? m_comparison->again() : m_comparison->changed();
      }
      updateTitle();
    };
    ++m_changing;
    if (change.box) {
      std::vector<std::uint8_t> box(sizeof(RectF));
      std::memcpy(box.data(), &*change.box, sizeof(RectF));
      m_helper->request(change.msg, box, std::move(answered));
      return;
    }
    if (change.fd) {
      m_helper->request(change.msg, change.fd->get(), std::move(answered));
      return;
    }
    if (!change.payload.empty()) {
      m_helper->request(change.msg, {change.payload.begin(), change.payload.end()}, std::move(answered));
      return;
    }
    if (change.body.empty()) {
      m_helper->request(change.msg, std::move(answered));
      return;
    }
    const int fd = annot::sealedMemfd(change.body);
    m_helper->request(change.msg, fd, std::move(answered)); // answers at once without an fd
    if (fd >= 0) {
      close(fd);
    }
  }

  void ViewerWindow::addMark(std::size_t page, std::uint32_t kind, std::uint32_t rgb, std::vector<std::uint8_t> body,
                             std::function<void(std::uint32_t)> done) {
    change({.msg = {.op = preview::op::AnnotAdd, .a = static_cast<std::uint32_t>(page), .b = kind, .c = rgb}, .body = std::move(body)},
           std::move(done));
  }

  void ViewerWindow::removeMark(std::uint32_t id) {
    if (m_stamp && m_stamp->id == id) {
      const std::size_t page = m_stamp->page;
      m_stamp.reset();
      fillMarks(page);
    }
    if (m_shapeFocus && m_shapeFocus->id == id) {
      dropShape();
    }
    change({.msg = {.op = preview::op::AnnotRemove, .b = id}});
  }

  void ViewerWindow::moveStamp(const RectF& box) {
    m_stamp->at = m_stamp->box = box;
    change({.msg = {.op = preview::op::AnnotPlace, .b = m_stamp->id}, .box = toFile(m_stamp->page, box)});
  }

  void ViewerWindow::history(std::uint32_t op) {
    if (m_stamp) {
      const std::size_t page = m_stamp->page;
      m_stamp.reset(); // its mark may go or move
      fillMarks(page);
    }
    dropShape();
    cancelTyping();
    if (m_edit) {
      m_edit->finish();
    }
    change({.msg = {.op = op}});
  }

  void ViewerWindow::undo() {
    if (m_edit && m_edit->undo()) {
      return;
    }
    if (writing()) { // it is what waits that goes
      m_wordEdit->then([this] { history(preview::op::Undo); });
      return;
    }
    if (m_depth > 0 || m_changing > 0) {
      history(preview::op::Undo);
    }
  }

  void ViewerWindow::redo() {
    if (m_edit && m_edit->redo()) {
      return;
    }
    if (writing()) {
      m_wordEdit->then([this] { history(preview::op::Redo); });
      return;
    }
    if (m_mode == Mode::Pdf) {
      history(preview::op::Redo);
    }
  }

  void ViewerWindow::enterWord() {
    m_wordEdit = std::make_unique<WordEdit>(WordEdit::Host{
        .window = &m_window, .helper = [this] { return m_helper.get(); }, .zoom = [this] { return m_model.zoom(); },
        .fromFile = [this](std::size_t page, const RectF& area) { return fromFile(page, area); },
        .toFile = [this](std::size_t page, annot::Point at) { return toFile(page, at); },
        .change =
            [this](preview::HelperMsg msg, std::vector<std::uint8_t> body, std::function<void(std::uint32_t)> done, std::function<void()> refused) {
              change({.msg = msg, .body = std::move(body)}, std::move(done), [refused = std::move(refused)](std::uint32_t) { refused(); });
            },
        .newStep = [this] { return std::exchange(m_stepEnds, false) || (m_changing == 0 && m_savedDepth == m_depth); },
        .history = [this](bool again) { again ? redo() : undo(); },
        .reveal = [this](std::size_t page, const RectF& area) { keepInView(page, area); },
        .follow =
            [this](std::size_t page, annot::Point at) {
              const PageLink* link = linkAt(page, at.x, at.y);
              if (link == nullptr) {
                return false;
              }
              follow(PageLink(*link));
              return true;
            },
        .looks = [this] { syncWordBar(); },
        .settled = [this] { DeferredCall::callLaterIfAlive(m_alive, [this] { saveWaiting(); }); },
        .styles = [this] { wordStylesKnown(); }, .counted = [this] { showWordCount(); },
        .painter = [this] { pickUpLook(); },
        .chosen = [this] { paintWords(); }, .coming = [this](std::size_t page) { return m_swaps.contains(page); }});
    if (!m_lost && m_helper) {
      m_wordEdit->begin();
    }
  }

  // Only as far as it takes: the page is not to jump under who writes on it.
  void ViewerWindow::keepInView(std::size_t page, const RectF& area) {
    if (m_scroll == nullptr || page >= m_model.pageCount()) {
      return;
    }
    const float margin = Tokens::spaceP24 * m_window.uiScale();
    const float from = Tokens::componentPagePadding * m_window.uiScale() + m_model.pageBox(page).y0; // in what scrolls
    const float top = from + area.y0 * m_model.zoom() - margin;
    const float bottom = from + area.y1 * m_model.zoom() + margin;
    const float view = m_scroll->height() - barSpace();
    if (const float at = m_scroll->scrollTarget(); bottom - top < view && (top < at || bottom > at + view)) {
      m_scroll->glideTo(std::max(0.0F, top < at ? top : bottom - view));
    }
  }

  void ViewerWindow::enterEdit() {
    m_edit = std::make_unique<PageEdit>(PageEdit::Host{
        .window = &m_window, .helper = [this] { return m_helper.get(); },
        .sheet = [this](std::size_t page) { return page < m_markLayers.size() && m_markLayers[page] != nullptr ? m_markLayers[page]->parent() : nullptr; },
        .size = [this](std::size_t page) { return m_model.pageSize(page); }, .zoom = [this] { return m_model.zoom(); },
        .renderPage = [this](std::size_t page) { return renderPage(page); },
        .fromFile = [this](std::size_t page, const RectF& area) { return fromFile(page, area); },
        .toFile = [this](std::size_t page, const RectF& area) { return toFile(page, area); },
        .visible =
            [this] {
              const float top = m_scroll != nullptr ? m_scroll->scrollOffset() : m_scrollOffset;
              return m_model.visiblePages(top, top + (m_scroll != nullptr ? m_scroll->height() : m_areaHeight));
            },
        .change =
            [this](preview::HelperMsg msg, std::vector<std::uint8_t> body, std::optional<RectF> box,
                   std::function<void(std::span<const std::uint8_t>)> made, std::function<void(std::uint32_t)> refused) {
              change({.msg = msg, .body = std::move(body), .box = box, .made = std::move(made)}, {}, std::move(refused));
            },
        .reveal = [this](std::size_t page, const RectF& area) { keepInView(page, area); },
        .draw = [this](std::size_t page) { rerenderPage(page); }, .drop = [this](TextureHandle texture) { m_dropped.push_back(texture); },
        .changing = [this] { return m_changing > 0; }, .bars = [this] { refreshBars(); }, .history = [this] { syncHistory(); },
        .toast =
            [this](std::string text) {
              if (m_toast) {
                m_toast(std::move(text), {}, {});
              }
            },
        .chooser = [this] { return m_chooser ? m_chooser() : nullptr; }});
  }

  std::uint64_t ViewerWindow::keepInk(PendingInk ink) {
    ink.id = m_nextInk++;
    m_pendingInk.push_back(std::move(ink));
    return m_pendingInk.back().id;
  }

  void ViewerWindow::inkTaken(std::uint64_t id) {
    if (const auto it = std::ranges::find(m_pendingInk, id, &PendingInk::id); it != m_pendingInk.end()) {
      it->shownAfter = m_renderOrdinal; // a render sent after this one shows it
    }
  }

  void ViewerWindow::inkDropped(std::uint64_t id) {
    if (const auto it = std::ranges::find(m_pendingInk, id, &PendingInk::id); it != m_pendingInk.end()) {
      const std::size_t page = it->page;
      m_pendingInk.erase(it);
      fillMarks(page);
      m_window.invalidate();
    }
  }

} // namespace viewer
