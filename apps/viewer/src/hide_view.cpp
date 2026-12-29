#include "hide_view.h"

#include "app/app_loop.h"
#include "app/app_window.h"
#include "app/file_chooser.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "new_file.h"
#include "tokens/sidebar.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/checkbox.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"
#include "ui/controls/scroll_view.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <glib.h>
#include <sys/mman.h>
#include <unistd.h>

namespace viewer {

  namespace {
    constexpr Logger kLog("viewer");
    constexpr float kRail = 120.0F; // the sidebar of a narrow window has less
    constexpr float kListWide = 280.0F;
    constexpr float kListHigh = 420.0F;
    constexpr std::chrono::seconds kPatience{120}; // a long document is read three times
    constexpr float kFound = 0.16F; // how strong the places show that stay

    std::string countOf(const char* one, const char* many, std::size_t count) {
      return count == 1 ? i18n::tr(one) : i18n::tr(many, "count", count);
    }

    std::unique_ptr<Label> words(std::string text, ColorRole role, float s, float size, FontWeight weight = FontWeight::Normal) {
      return ui::label({.text = std::move(text), .fontSize = size * s, .fontWeight = weight, .color = colorSpecFromRole(role), .maxLines = 1,
                        .ellipsize = TextEllipsize::End});
    }
  } // namespace

  HideView::HideView(Host host) : m_host(std::move(host)) {}

  HideView::~HideView() { dropHelper(); }

  void HideView::dropHelper() {
    ++m_generation;
    if (m_helper) {
      m_host.loop->removeSource(m_helper.get());
      m_helper.reset();
    }
  }

  void HideView::start() {
    if (m_stale) {
      m_stale = false;
      m_looked = false;
      m_details.reset();
      m_list.again();
      std::vector<std::string> asked;
      for (const HideRow& row : m_list.rows()) {
        if (row.what == HideRow::What::Words) {
          asked.push_back(row.words);
        }
      }
      if (!asked.empty()) {
        look(std::move(asked));
      }
    }
    if (!m_looked) {
      m_looked = true;
      m_pictures = 0;
      look({});
    }
    if (!m_details) {
      askDetails();
    }
  }

  void HideView::stop() {
    leave();
    m_current.reset();
  }

  void HideView::changed() {
    m_stale = true;
    ++m_scan;
    m_asks.clear();
    m_names.clear();
    m_asking = false;
    m_hover.reset();
    m_current.reset();
  }

  // ---- what the document says ----

  void HideView::look(std::vector<std::string> asked) {
    // As many words at once as a request holds.
    std::vector<std::vector<std::string>> parts;
    std::size_t bytes = preview::kMaxPayload;
    for (std::string& one : asked) {
      if (one.size() > preview::kMaxPayload) {
        continue; // where it was picked it still goes
      }
      if (parts.empty() || bytes + one.size() + 1 > preview::kMaxPayload) {
        parts.emplace_back();
        bytes = 0;
      }
      bytes += one.size() + 1;
      parts.back().push_back(std::move(one));
    }
    if (asked.empty()) {
      parts.emplace_back();
    }
    for (const auto& part : parts) {
      for (std::size_t page = m_host.pages(); page-- > 0;) {
        m_asks.push_back({.page = page, .words = part});
      }
    }
    next();
  }

  void HideView::next() {
    preview::HelperClient* helper = m_host.helper();
    if (m_asking || helper == nullptr) {
      return;
    }
    if (m_asks.empty()) {
      if (!m_names.empty()) {
        look(std::exchange(m_names, {}));
        return;
      }
      refresh(true); // it has looked everywhere
      return;
    }
    const Ask ask = std::move(m_asks.back());
    m_asks.pop_back();
    std::vector<std::uint8_t> payload;
    for (const std::string& one : ask.words) {
      if (!payload.empty()) {
        payload.push_back('\n');
      }
      payload.insert(payload.end(), one.begin(), one.end());
    }
    m_asking = true;
    helper->request({.op = preview::op::HideFind, .a = static_cast<std::uint32_t>(ask.page)}, payload,
                    [this, ask, scan = m_scan, alive = std::weak_ptr<bool>(m_alive)](const preview::HelperReply& reply) {
                      if (alive.expired() || scan != m_scan) {
                        return;
                      }
                      m_asking = false;
                      if (reply.msg.op == preview::op::HideFound) {
                        std::vector<HidePlace> finds;
                        if (reply.data != nullptr) {
                          finds = readFinds(ask.page, reply.msg.b, reply.data->bytes());
                        }
                        if (ask.words.empty()) {
                          if (m_list.addKinds(std::move(finds))) {
                            for (const HideRow& row : m_list.rows()) {
                              if (row.what == HideRow::What::Words && !row.asked && row.places.empty() && !std::ranges::contains(m_names, row.words)) {
                                m_names.push_back(row.words);
                              }
                            }
                          }
                        } else {
                          std::map<std::uint32_t, std::vector<HidePlace>> by;
                          for (HidePlace& place : finds) {
                            by[place.kind].push_back(std::move(place));
                          }
                          for (auto& [kind, places] : by) {
                            const std::uint32_t word = (kind & ~(find::Spelled | find::Maybe)) - find::Words;
                            if (word < ask.words.size()) {
                              m_list.addWords(ask.words[word], std::move(places));
                            }
                          }
                        }
                        if (ask.words.empty() && reply.msg.c != 0) {
                          ++m_pictures;
                        }
                        if (reply.msg.b > 0) {
                          refresh(true);
                        }
                      }
                      next();
                    });
  }

  void HideView::askDetails() {
    m_details = 0;
    m_host.document([this, alive = std::weak_ptr<bool>(m_alive)](std::shared_ptr<preview::SharedFd> fd) {
      if (alive.expired() || !fd || m_working) {
        return;
      }
      dropHelper();
      m_helper = preview::HelperClient::start(preview::HelperKind::Copy, "-", kPatience);
      if (!m_helper) {
        return;
      }
      m_host.loop->addSource(m_helper.get());
      m_helper->request({.op = preview::op::CopyOpen}, fd->get(), [this, fd, generation = m_generation](const preview::HelperReply& reply) {
        if (generation != m_generation) {
          return;
        }
        if (reply.msg.op == preview::op::CopyInfo) {
          m_details = reply.msg.e;
          refresh(true);
        }
        // Out of its own reply: the copy gets a helper with the document as it is by then.
        DeferredCall::callLaterIfAlive(m_alive, [this, generation] {
          if (generation == m_generation) {
            dropHelper();
          }
        });
      });
    });
  }

  // ---- what goes ----

  void HideView::addWords(std::size_t page, std::vector<RectF> areas, const std::string& text) {
    const std::string asked = wordsToHide(text);
    if (areas.empty() || asked.empty()) {
      return;
    }
    const bool known = std::ranges::any_of(m_list.rows(), [&](const HideRow& r) { return r.words == asked && !r.places.empty(); });
    m_list.hideWords(asked, page, std::move(areas));
    if (!known) {
      look({asked});
    }
    refresh(true);
  }

  void HideView::addPart(std::size_t page, const RectF& area) {
    m_list.hidePart(page, area);
    refresh(true);
  }

  void HideView::type(const std::string& text) {
    const std::string now = wordsToHide(text);
    if (now == m_typed) {
      return;
    }
    // What was typed on the way here leaves the list, unless some of it was picked.
    for (std::size_t i = 0; i < m_list.rows().size(); ++i) {
      const HideRow& row = m_list.rows()[i];
      if (row.what == HideRow::What::Words && row.words == m_typed && row.asked && !row.all && row.hidden() == 0) {
        m_list.drop(i);
        break;
      }
    }
    std::erase_if(m_asks, [this](const Ask& ask) { return ask.words.size() == 1 && ask.words.front() == m_typed; });
    m_current.reset();
    m_hover.reset();
    m_typed = now.size() > 1 ? now : std::string{};
    if (!m_typed.empty()) {
      const bool known = std::ranges::any_of(m_list.rows(), [&](const HideRow& r) { return r.words == m_typed; });
      m_list.ask(m_typed, true, false);
      if (!known) {
        look({m_typed});
      }
    }
    refresh(true);
  }

  void HideView::take(const std::string& text) {
    type(text);
    if (!m_typed.empty()) {
      const std::size_t row = m_list.ask(m_typed, true, true);
      m_typed.clear(); // it stays now
      m_current.reset();
      walk(row);
      refresh(true);
    }
  }

  void HideView::hover(std::size_t page, float x, float y) {
    if (const auto at = m_list.at(page, x, y); at != m_hover) {
      m_hover = at;
      m_host.marks();
    }
  }

  void HideView::leave() {
    if (std::exchange(m_hover, std::nullopt)) {
      m_host.marks();
    }
  }

  bool HideView::press(std::size_t page, float x, float y) {
    const auto at = m_list.at(page, x, y);
    if (at) {
      m_list.toggle(at->row, at->place);
      m_hover.reset();
      m_current.reset();
      refresh(true);
    }
    return at.has_value();
  }

  void HideView::walk(std::size_t row) {
    if (row >= m_list.rows().size() || m_list.rows()[row].places.empty()) {
      return;
    }
    const std::size_t count = m_list.rows()[row].places.size();
    m_current = HideList::At{.row = row, .place = m_current && m_current->row == row ? (m_current->place + 1) % count : 0};
    const HidePlace& place = m_list.rows()[row].places[m_current->place];
    m_host.reveal(place.page, m_host.shown(place.page, place.areas.front()));
    refresh(true);
  }

  void HideView::refresh(bool rows) {
    m_host.marks();
    m_host.bars();
    if (rows && (m_side != nullptr || m_listButton != nullptr)) {
      m_host.sidebar();
    }
  }

  void HideView::draw(Node& layer, std::size_t page, float zoom, const ColorSpec& ink) const {
    const float s = m_host.window->uiScale();
    const auto add = [&](const RectF& r, float out, ui::BoxProps props) {
      props.width = (r.x1 - r.x0) * zoom + 2.0F * out;
      props.height = (r.y1 - r.y0) * zoom + 2.0F * out;
      props.participatesInLayout = false;
      auto box = ui::box(std::move(props));
      box->setPosition(r.x0 * zoom - out, r.y0 * zoom - out);
      layer.addChild(std::move(box));
    };
    const auto each = [&](const auto& run) {
      for (std::size_t r = 0; r < m_list.rows().size(); ++r) {
        const auto& all = m_list.rows()[r].places;
        for (std::size_t p = 0; p < all.size(); ++p) {
          for (const RectF& area : all[p].areas) {
            if (all[p].page == page) {
              run(HideList::At{.row = r, .place = p}, all[p].hidden, m_host.shown(page, area));
            }
          }
        }
      }
    };
    each([&](const HideList::At& at, bool hidden, const RectF& shown) {
      if (!hidden) {
        add(shown, 0.0F, {.fill = colorSpecFromRole(ColorRole::Accent), .radius = 2.0F * s, .opacity = m_hover == at ? 2.0F * kFound : kFound});
      }
    });
    each([&](const HideList::At& at, bool hidden, const RectF& shown) {
      if (hidden) {
        // Under the pointer the words show through, to see what is there.
        add(shown, 0.0F, {.fill = ink, .radius = 2.0F * s, .opacity = m_hover == at ? 0.35F : 1.0F});
      }
      if (m_current == at) {
        const float line = 1.5F * s;
        add(shown, 2.0F * line, {.border = colorSpecFromRole(ColorRole::Accent), .borderWidth = line, .radius = 2.0F * s + 2.0F * line});
      }
    });
  }

  // ---- the list ----

  std::string HideView::title(const HideRow& row) const {
    if (row.what == HideRow::What::Words) {
      return row.words;
    }
    if (row.what == HideRow::What::Maybe) {
      return row.places.empty() ? row.words : row.places.front().text;
    }
    if (row.what == HideRow::What::Parts) {
      return i18n::tr("viewer.hide.parts");
    }
    switch (row.kind) {
    case find::Phone: return i18n::tr("viewer.hide.phones");
    case find::Mail: return i18n::tr("viewer.hide.mails");
    case find::Account: return i18n::tr("viewer.hide.accounts");
    case find::Birth: return i18n::tr("viewer.hide.births");
    default: return i18n::tr("viewer.hide.papers");
    }
  }

  std::string HideView::places(const HideRow& row) const {
    const std::size_t all = row.places.size();
    const std::size_t some = row.hidden();
    if (all == 0) {
      return i18n::tr(m_asks.empty() && !m_asking ? "viewer.hide.not-there" : "viewer.hide.looking");
    }
    if (some > 0 && some < all) {
      return i18n::tr("viewer.hide.some-places", "some", some, "count", all);
    }
    const std::string text = countOf("viewer.hide.place", "viewer.hide.places", all);
    const std::string other = row.what == HideRow::What::Maybe ? i18n::tr("viewer.hide.maybe", "name", row.words) : row.spelled();
    return other.empty() ? text : text + " · " + other;
  }

  std::unique_ptr<Node> HideView::buildRow(const std::string& name, const std::string& about, float width, std::optional<bool> on,
                                           std::function<void(bool)> tick, std::function<void()> press, bool current) const {
    const float s = m_host.window->uiScale();
    const float pad = Tokens::spaceP8 * s;
    const float high = Tokens::sizeControlL * s;
    const float check = 2.0F * pad + Tokens::spaceP16 * s;
    auto line = ui::row({.align = FlexAlign::Center, .radius = Style::scaledRadius(Tokens::componentSidebarRowRadius, s), .minHeight = high, .width = width});
    if (current) {
      line->setFill(colorSpecFromRole(ColorRole::Fill1));
    }
    line->addChild(ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center, .minHeight = high, .width = check},
                           ui::checkbox({.checked = on.value_or(true), .enabled = on.has_value(), .scale = s, .onChange = std::move(tick)})));
    auto both = ui::column({.align = FlexAlign::Start, .justify = FlexJustify::Center, .gap = 0.0F, .minHeight = high, .width = width - check, .onClick = std::move(press)});
    both->setPadding(Tokens::spaceP4 * s, pad, Tokens::spaceP4 * s, 0.0F);
    std::array lines{words(name, ColorRole::Label1, s, Style::fontSizeBody), words(about, ColorRole::Label2, s, Tokens::typeFootnote.size)};
    for (std::unique_ptr<Label>& label : lines) {
      label->setMaxWidth(width - check - pad);
      both->addChild(std::move(label));
    }
    line->addChild(std::move(both));
    return line;
  }

  std::unique_ptr<Node> HideView::buildList(float width) {
    const float s = m_host.window->uiScale();
    auto scroll = ui::scrollView({.out = &m_scroll, .scrollbarVisible = false, .viewportPaddingH = 0.0F, .viewportPaddingV = 0.0F,
                                  .onScrollChanged = [this](float at) { m_scrolled = at; }});
    scroll->content()->setGap(Tokens::spaceP2 * s);
    scroll->content()->setAlign(FlexAlign::Stretch);
    const auto head = [&](const char* key) {
      auto row = ui::row({.align = FlexAlign::Center}, words(i18n::tr(key), ColorRole::Label2, s, Tokens::typeFootnote.size, FontWeight::SemiBold));
      row->setPadding(Tokens::spaceP4 * s, Tokens::spaceP8 * s);
      scroll->content()->addChild(std::move(row));
    };
    const auto say = [&](const std::string& text) {
      auto row = ui::row({}, ui::label({.text = text, .fontSize = Tokens::typeFootnote.size * s, .color = colorSpecFromRole(ColorRole::Label2),
                                        .maxWidth = width - 2.0F * Tokens::spaceP8 * s, .maxLines = 6}));
      row->setPadding(Tokens::spaceP4 * s, Tokens::spaceP8 * s);
      scroll->content()->addChild(std::move(row));
    };
    head("viewer.hide.found");
    for (std::size_t i = 0; i < m_list.rows().size(); ++i) {
      const HideRow& row = m_list.rows()[i];
      // The box takes all its places; beside it a press goes from one to the next.
      scroll->content()->addChild(buildRow(title(row), places(row), width, row.hidden() > 0, [this, i](bool on) {
        m_list.setAll(i, on);
        m_current.reset();
        m_hover.reset();
        refresh(true);
      }, [this, i] { walk(i); }, m_current && m_current->row == i));
    }
    if (m_asking || !m_asks.empty()) {
      say(i18n::tr("viewer.hide.looking"));
    } else if (m_list.rows().empty() && m_pictures < m_host.pages()) {
      say(i18n::tr("viewer.hide.nothing"));
    }
    if (m_pictures > 0) {
      say(countOf("viewer.hide.picture", "viewer.hide.pictures", m_pictures));
    }
    const std::uint32_t details = m_details.value_or(0);
    if (details != 0) {
      auto line = ui::row({});
      line->setPadding(Tokens::spaceP8 * s, Tokens::spaceP8 * s);
      line->addChild(ui::box({.fill = colorSpecFromRole(ColorRole::Separator), .width = width - 2.0F * Tokens::spaceP8 * s, .height = std::max(1.0F, 0.5F * s)}));
      scroll->content()->addChild(std::move(line));
      head("viewer.hide.also");
      if ((details & ~preview::kHiddenVersions) != 0) {
        const bool places = (details & preview::kHiddenPlaces) != 0;
        scroll->content()->addChild(buildRow(i18n::tr("viewer.hide.details"), i18n::tr(places ? "viewer.hide.details-places" : "viewer.hide.details-about"), width,
                                             m_clean, [this](bool on) { m_clean = on; }));
      }
      if ((details & preview::kHiddenVersions) != 0) {
        // An older version still says what is hidden in this one.
        scroll->content()->addChild(buildRow(i18n::tr("viewer.hide.versions"), i18n::tr("viewer.hide.versions-about"), width, std::nullopt));
      }
    }
    scroll->setScrollOffset(m_scrolled);
    return scroll;
  }

  std::unique_ptr<Node> HideView::buildSidebar(float width) {
    forgetSidebar();
    const float s = m_host.window->uiScale();
    if (width < kRail * s) { // the window is narrow: the list opens over it
      auto side = ui::column({.align = FlexAlign::Stretch, .width = width, .flexGrow = 1.0F});
      side->addChild(ui::button({.out = &m_listButton, .glyph = std::string("list-check"), .glyphSize = Tokens::sizeSymbol * s, .variant = ButtonVariant::Tonal,
                                 .tooltip = i18n::tr("viewer.hide.list"), .radius = Style::scaledRadius(Tokens::componentSidebarRowRadius, s), .width = width,
                                 .height = Tokens::sizeControlL * s, .onClick = [this] { openList(); }}));
      return side;
    }
    auto list = buildList(width);
    list->setFlexGrow(1.0F);
    m_side = list.get();
    return list;
  }

  void HideView::openList() {
    const float pad = Tokens::spaceP8;
    m_host.window->openPopover(m_listButton, kListWide + 2.0F * pad, kListHigh, [this, pad](float s) {
      auto panel = ui::column({.align = FlexAlign::Stretch});
      panel->setPadding(pad * s);
      auto list = buildList(kListWide * s);
      list->setFlexGrow(1.0F);
      panel->addChild(std::move(list));
      return panel;
    }, AppPopover::Side::Below, [this, alive = std::weak_ptr<bool>(m_alive)](bool open) {
      if (!alive.expired() && !open) {
        m_scroll = nullptr;
      }
    });
  }

  void HideView::forgetSidebar() {
    m_side = nullptr;
    m_scroll = nullptr;
    m_listButton = nullptr;
  }

  void HideView::addTools(Flex& bar, bool wide) {
    const float s = m_host.window->uiScale();
    const auto boxes = m_list.boxes();
    if (wide || boxes.empty()) {
      auto told = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
      told->setPadding(0.0F, Tokens::spaceP8 * s);
      if (!boxes.empty()) {
        told->addChild(ui::box({.fill = fixedColorSpec(rgbHex(0x111111)), .border = colorSpecFromRole(ColorRole::Separator), .borderWidth = std::max(1.0F, 0.5F * s),
                                .radius = 3.0F * s, .width = 22.0F * s, .height = 12.0F * s}));
      }
      // The parts someone drew are as large as they were drawn.
      const bool alike = boxes.size() > 1 && std::ranges::all_of(boxes, &HideList::Box::words);
      told->addChild(words(boxes.empty() ? i18n::tr("viewer.hide.start")
                           : alike       ? i18n::tr("viewer.hide.boxes-alike", "count", boxes.size())
                                         : countOf("viewer.hide.box", "viewer.hide.boxes", boxes.size()),
                           ColorRole::Label1, s, Style::fontSizeBody));
      bar.addChild(std::move(told));
    }
    bar.addChild(ui::button({.text = i18n::tr(m_working ? "viewer.hide.working" : "viewer.hide.go"), .enabled = !boxes.empty() && !m_working,
                             .variant = ButtonVariant::Primary, .radius = Tokens::sizeControlM * s / 2.0F, .height = Tokens::sizeControlM * s,
                             .onClick = [this] { hideForGood(); }}));
  }

  // ---- the copy ----

  void HideView::hideForGood() {
    if (m_working || m_list.boxes().empty()) {
      return;
    }
    const std::string name = i18n::tr("viewer.hide.name", "name", m_host.path.stem().string()) + ".pdf";
    const std::filesystem::path folder = m_host.path.parent_path();
    if (access(folder.c_str(), W_OK) == 0) {
      write(freeName(folder / name));
      return;
    }
    if (m_host.chooser() == nullptr) {
      return;
    }
    m_host.window->exportHandle([this, name, alive = std::weak_ptr<bool>(m_alive)](const std::string& parent) {
      if (alive.expired()) {
        return;
      }
      m_host.chooser()->saveFile(parent, i18n::tr("viewer.copy.where"), name, [this, alive](std::optional<std::filesystem::path> path) {
        if (!alive.expired() && path) {
          if (g_ascii_strcasecmp(path->extension().c_str(), ".pdf") != 0) {
            *path += ".pdf";
          }
          write(*path);
        }
      });
    });
  }

  void HideView::write(const std::filesystem::path& target) {
    if (m_working) {
      return;
    }
    m_working = true;
    m_host.bars();
    const auto boxes = m_list.boxes();
    kLog.info("hiding {} places", boxes.size());
    auto body = hideBody(boxes, m_clean ? preview::kCopyClean : 0);
    m_host.document([this, target, body = std::move(body), alive = std::weak_ptr<bool>(m_alive)](std::shared_ptr<preview::SharedFd> fd) {
      if (alive.expired()) {
        return;
      }
      dropHelper();
      m_helper = fd ? preview::HelperClient::start(preview::HelperKind::Copy, "-", kPatience) : nullptr;
      const int list = m_helper ? memfd_create("viewer-hide", MFD_CLOEXEC) : -1;
      auto places = std::make_shared<preview::SharedFd>(list);
      if (list < 0 || ::write(list, body.data(), body.size()) != static_cast<ssize_t>(body.size()) || lseek(list, 0, SEEK_SET) != 0) {
        failed("viewer.hide.failed");
        return;
      }
      m_host.loop->addSource(m_helper.get());
      const std::uint64_t generation = m_generation;
      m_helper->request({.op = preview::op::CopyOpen}, fd->get(), [this, fd, places, target, generation](const preview::HelperReply& opened) {
        if (generation != m_generation) {
          return;
        }
        if (opened.msg.op != preview::op::CopyInfo) {
          failed("viewer.hide.failed");
          return;
        }
        m_helper->request({.op = preview::op::CopyHide}, places->get(), [this, places, target, generation](const preview::HelperReply& made) {
          if (generation != m_generation) {
            return;
          }
          const preview::HelperMsg told = made.msg;
          if (told.op != preview::op::CopyHidden || told.c > 0) {
            kLog.warn("nothing was hidden: {} left, error {}", told.op == preview::op::CopyHidden ? told.c : 0, told.op == preview::op::Error ? told.a : 0);
            failed(told.op == preview::op::CopyHidden ? "viewer.hide.left" : "viewer.hide.failed");
            return;
          }
          const auto file = NewFile::at(target);
          if (!file) {
            kLog.warn("cannot write the copy: {}", std::strerror(errno));
            failed("viewer.copy.not-saved");
            return;
          }
          m_helper->request({.op = preview::op::CopySave}, file->fd(), [this, file, target, told, generation](const preview::HelperReply& reply) {
            NewFile::finish(file, generation == m_generation && reply.msg.op == preview::op::Saved,
                            [this, target, told, alive = std::weak_ptr<bool>(m_alive)](bool ok) {
                              if (alive.expired()) {
                                return;
                              }
                              if (ok) {
                                ended(target, told);
                              } else {
                                failed("viewer.copy.not-saved");
                              }
                            });
          });
        });
      });
    });
  }

  void HideView::ended(const std::filesystem::path& target, const preview::HelperMsg& told) {
    kLog.info("hid {} boxes, {} fonts keep its letters; the same words show {} times elsewhere, likely other spellings {} times", told.a, told.e, told.d, told.b);
    m_working = false;
    dropHelper();
    m_host.bars();
    std::string text = i18n::tr("viewer.hide.done", "name", target.filename().string());
    if (told.d > 0) {
      text += " " + countOf("viewer.hide.stays-one", "viewer.hide.stays", told.d);
    }
    if (told.b > 0) {
      text += " " + countOf("viewer.hide.other-one", "viewer.hide.other", told.b);
    }
    if (told.e > 0) {
      text += " " + i18n::tr("viewer.hide.fonts");
    }
    if (m_pictures > 0) {
      text += " " + i18n::tr("viewer.hide.unread");
    }
    m_host.open(target);
    m_host.toast(std::move(text), i18n::tr("viewer.copy.show"), [target] { showInFiles(target); });
  }

  void HideView::failed(const std::string& why) {
    m_working = false;
    DeferredCall::callLaterIfAlive(m_alive, [this, generation = m_generation] {
      if (generation == m_generation && !m_working) {
        dropHelper();
      }
    });
    m_host.bars();
    m_host.toast(i18n::tr(why.c_str()), {}, {});
  }

} // namespace viewer
