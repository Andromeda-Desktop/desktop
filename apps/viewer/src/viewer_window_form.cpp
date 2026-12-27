#include "viewer_window.h"

#include "app/app_window.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "ui/controls/scroll_view.h"

#include <algorithm>

// The places of a page that wait to be filled in though the file has no fields for them. They show while Sign is in hand,
// and one that is filled in becomes a field of the file.
namespace viewer {

  namespace {
    constexpr Logger kLog("viewer");
    // When none of the first pages is a form the rest is looked at only as it comes into view.
    constexpr std::size_t kLookFirst = 60;

    bool over(const RectF& a, const RectF& b) {
      const float x = (a.x0 + a.x1) / 2.0F;
      const float y = (a.y0 + a.y1) / 2.0F;
      return x > b.x0 && x < b.x1 && y > b.y0 && y < b.y1;
    }
  } // namespace

  std::optional<std::size_t> ViewerWindow::nextPlacePage() const {
    const auto open = [this](std::size_t page) { return !m_places.pages[page].known; };
    const float top = m_scroll != nullptr ? m_scroll->scrollOffset() : m_scrollOffset;
    const auto [first, last] = m_model.visiblePages(top, top + (m_scroll != nullptr ? m_scroll->height() : m_areaHeight));
    for (std::size_t page = first; page <= last && page < m_places.pages.size(); ++page) {
      if (open(page)) {
        return page;
      }
    }
    const std::size_t all = m_places.pages.size();
    const bool form = std::ranges::any_of(m_places.pages, &Places::Page::form);
    const std::size_t most = form || m_places.whole ? all : std::min(all, kLookFirst);
    for (std::size_t page = 0; page < most; ++page) {
      if (open(page)) {
        return page;
      }
    }
    return std::nullopt;
  }

  void ViewerWindow::lookForPlaces() {
    if (m_mode != Mode::Pdf || wordOf(m_tool) != Word::Sign || !m_helper || m_places.asked) {
      return;
    }
    if (m_places.own) {
      formLooked();
      return;
    }
    m_places.pages.resize(m_model.pageCount());
    const auto page = nextPlacePage();
    if (!page) {
      formLooked();
      return;
    }
    m_places.asked = true;
    m_places.pages[*page].known = true;
    m_helper->request({.op = preview::op::Places, .a = static_cast<std::uint32_t>(*page)},
                      [this, page = *page, generation = m_generation, age = m_places.age](const preview::HelperReply& reply) {
      if (generation != m_generation) {
        return;
      }
      m_places.asked = false;
      if (age == m_places.age && page < m_places.pages.size()) {
        if (reply.msg.op == preview::op::FieldsReply) {
          if ((reply.msg.c & 2) == 0) {
            forgetPlaces();
            m_places.own = true;
          } else {
            Places::Page& at = m_places.pages[page];
            at.form = (reply.msg.c & 1) != 0;
            at.found = reply.data != nullptr ? readFields(reply.data->bytes(), reply.msg.b) : std::vector<Field>{};
            if (at.form && !at.found.empty()) {
              kLog.info("page {} has {} places to fill in", page + 1, at.found.size());
            }
          }
        }
        showPlaces();
      }
      lookForPlaces();
      refreshFilled();
    });
  }

  bool ViewerWindow::lookingForPlaces() const { return wordOf(m_tool) == Word::Sign && m_places.asked; }

  void ViewerWindow::showPlaces() {
    const std::size_t before = std::erase_if(m_fields, [](const Field& f) { return f.place(); });
    std::vector<Field> shown;
    if (wordOf(m_tool) == Word::Sign && m_tool != Tool::Form) {
      for (const Places::Page& page : m_places.pages) {
        if (!page.form) {
          continue;
        }
        for (Field f : page.found) {
          f.box = fromFile(f.page, f.box);
          const bool taken = std::ranges::any_of(m_fields, [&](const Field& o) { return o.page == f.page && (over(f.box, o.box) || over(o.box, f.box)); });
          if (!taken) {
            shown.push_back(std::move(f));
          }
        }
      }
    }
    if (!shown.empty()) {
      m_fields.insert(m_fields.end(), std::make_move_iterator(shown.begin()), std::make_move_iterator(shown.end()));
      sortAsRead(m_fields);
    }
    // What was a place is a field now, and the keys go on in it.
    std::erase_if(m_places.making, [&](const Places::Made& made) {
      const auto it = std::ranges::find_if(m_fields, [&](const Field& f) { return f.page == made.page && !f.place() && over(made.box, f.box); });
      if (it != m_fields.end() && m_fieldFocus == made.id) {
        m_fieldFocus = it->id;
      }
      return it != m_fields.end();
    });
    if (before != 0 || !m_fields.empty()) {
      refreshMarks();
    }
  }

  void ViewerWindow::placesChanged(const std::vector<std::size_t>& pages) {
    for (const std::size_t page : pages) {
      if (page < m_places.pages.size()) {
        m_places.pages[page].known = false; // what was found shows until the page was looked at again
      }
    }
    ++m_places.age;
    lookForPlaces();
  }

  void ViewerWindow::forgetPlaces() {
    m_places = {.asked = m_places.asked, .whole = m_places.whole, .age = m_places.age + 1};
    std::erase_if(m_fields, [](const Field& f) { return f.place(); });
  }

  bool ViewerWindow::beingMade(const Field& place) const {
    return std::ranges::any_of(m_places.making, [&](const Places::Made& made) { return made.page == place.page && over(place.box, made.box); });
  }

  void ViewerWindow::fillPlace(const Field& field, const std::string& value, std::uint64_t kept) {
    std::vector<Making> all;
    const auto add = [&](const Field& f, bool chosen) {
      Making m = makingOf(f, toFile(f.page, f.box));
      if (chosen) {
        m.value = value;
      }
      all.push_back(std::move(m));
      m_places.making.push_back({.id = f.id, .page = f.page, .box = f.box});
    };
    add(field, true);
    if (field.kind == Field::Kind::Radio) { // with the other answers to its question
      for (const Field& f : m_fields) {
        if (f.kind == Field::Kind::Radio && f.group == field.group && f.id != field.id) {
          add(f, false);
        }
      }
    }
    change({.msg = {.op = preview::op::FieldsMake, .c = 1}, .body = makingBytes(all)}, [this, kept](std::uint32_t) { inkTaken(kept); },
           [this, kept](std::uint32_t) {
             inkDropped(kept);
             m_places.making.clear();
             if (m_toast) {
               m_toast(i18n::tr("viewer.sign.not-filled"), {}, {});
             }
           });
  }

  // A form somebody makes.

  void ViewerWindow::makeForm() {
    if (m_mode == Mode::Pdf) {
      setTool(Tool::Form);
    }
  }

  void ViewerWindow::enterForm() {
    m_formMaker = std::make_unique<FormMaker>(FormMaker::Host{
        .window = &m_window, .fields = [this]() -> const std::vector<Field>& { return m_fields; }, .zoom = [this] { return m_model.zoom(); },
        .size =
            [this](std::size_t page) {
              const RectF box = m_model.pageBox(page);
              return std::pair((box.x1 - box.x0) / m_model.zoom(), (box.y1 - box.y0) / m_model.zoom());
            },
        .toFile = [this](std::size_t page, const RectF& box) { return toFile(page, box); },
        .change =
            [this](preview::HelperMsg msg, std::vector<std::uint8_t> body, std::function<void(bool)> done) {
              change({.msg = msg, .body = std::move(body)}, [done](std::uint32_t) { done(true); }, [done](std::uint32_t) { done(false); });
            },
        .bars = [this] {
          if (m_tool == Tool::Form) {
            refreshBars();
          }
        },
        .draw = [this](std::size_t page) {
          fillMarks(page);
          m_window.invalidate();
        },
        .reveal = [this](std::size_t page, const RectF& box) { reveal(page, box); },
        .toast = [this](std::string text) {
          if (m_toast) {
            m_toast(std::move(text), {}, {});
          }
        },
        .look = [this] {
          m_places.whole = true;
          lookForPlaces();
        },
        .done = [this] {
          if (m_tool == Tool::Form) {
            setTool(Tool::Type);
          }
        }});
  }

  void ViewerWindow::formLooked() {
    if (!std::exchange(m_places.whole, false) || m_tool != Tool::Form || !m_formMaker) {
      return;
    }
    std::vector<Making> all;
    for (const Places::Page& page : m_places.pages) {
      for (const Field& f : page.found) {
        all.push_back(makingOf(f, f.box));
      }
    }
    m_formMaker->found(std::move(all));
  }

} // namespace viewer
