#include "viewer_window.h"

#include "app/app_window.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "new_file.h"
#include "protocols/async_file_writer.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cctype>
#include <fcntl.h>
#include <glib.h>
#include <set>
#include <unistd.h>

// Seals in the window: who sealed the document and what changed since, and the way to a new one.
namespace viewer {

  namespace {
    constexpr Logger kLog("viewer.seal");

    constexpr float kInner = 340.0F;
    constexpr std::size_t kMost = 3;
    constexpr float kLineUnder = 11.0F; // points: the line a seal puts under a signature
    constexpr float kLineWide = 170.0F;
    const float& pad() { return Tokens::spaceP16; }
    const float& line() { return Tokens::typeBody.line; }
    const float& small() { return Tokens::typeFootnote.line; }

    // What happened to the file after a seal, in a sentence.
    std::string whatChanged(const Seal& seal) {
      std::set<std::string> filled;
      std::set<std::size_t> marked;
      std::set<std::size_t> pages;
      std::set<std::size_t> removed;
      std::set<std::size_t> sealed;
      bool moved = false;
      bool other = false;
      for (const SealChange& c : seal.changes) {
        switch (c.kind) {
        case SealChange::Kind::Filled: filled.insert(c.field); break;
        case SealChange::Kind::Marked: marked.insert(c.page.value_or(0) + 1); break;
        case SealChange::Kind::Page: pages.insert(c.page.value_or(0) + 1); break;
        case SealChange::Kind::Removed: removed.insert(c.page.value_or(0) + 1); break;
        case SealChange::Kind::Sealed: sealed.insert(c.page.value_or(0) + 1); break;
        case SealChange::Kind::Pages: moved = true; break;
        case SealChange::Kind::Other: other = true; break;
        }
      }
      std::string out;
      const auto add = [&](std::string text) { out += (out.empty() ? "" : ", ") + std::move(text); };
      const auto onPages = [&](const std::set<std::size_t>& on, const char* one, const char* many) {
        if (on.size() == 1) {
          add(i18n::tr(one, "page", *on.begin()));
        } else if (!on.empty()) {
          add(i18n::tr(many, "count", on.size()));
        }
      };
      onPages(pages, "viewer.seals.page", "viewer.seals.pages");
      if (moved) {
        add(i18n::tr("viewer.seals.moved"));
      }
      onPages(removed, "viewer.seals.removed", "viewer.seals.removed-many");
      if (other) {
        add(i18n::tr("viewer.seals.other"));
      }
      if (filled.size() == 1 && !filled.begin()->empty()) {
        add(i18n::tr("viewer.seals.filled", "name", *filled.begin()));
      } else if (!filled.empty()) {
        add(i18n::tr("viewer.seals.filled-many", "count", filled.size()));
      }
      onPages(marked, "viewer.seals.marked", "viewer.seals.marked-many");
      onPages(sealed, "viewer.seals.sealed", "viewer.seals.sealed-many");
      if (!out.empty()) {
        out.front() = static_cast<char>(std::toupper(static_cast<unsigned char>(out.front())));
      }
      return out;
    }

    std::string nameOf(const Seal& seal) { return seal.name.empty() ? i18n::tr("viewer.seals.someone") : seal.name; }

    struct Line {
      std::string text;
      int lines = 1;
    };

    // What the popover says about one seal: a head, lines under it and up to two steps.
    struct Told {
      const char* glyph = "certificate";
      ColorRole color = ColorRole::Label2;
      std::string head;
      std::vector<Line> lines;
      bool offersKnow = false;
      bool offersBefore = false;
    };

    Told told(const Seal& seal) {
      Told out;
      const Sealed how = standing({seal});
      const std::string name = nameOf(seal);
      const std::string time = seal.made != 0 ? sealTime(seal.made, false) : std::string{};
      const std::string who = time.empty() ? name : name + ", " + time;
      switch (how) {
      case Sealed::Broken:
        out.glyph = "alert-triangle";
        out.color = ColorRole::Danger;
        out.head = i18n::tr("viewer.seals.broken");
        out.lines = {{who}, {i18n::tr("viewer.seals.broken-about"), 2}};
        return out;
      case Sealed::Altered:
        out.glyph = "alert-triangle";
        out.color = ColorRole::Danger;
        out.head = i18n::tr("viewer.seals.altered");
        out.lines = {{who}, {whatChanged(seal), 2}};
        break;
      case Sealed::Unclear:
        out.head = i18n::tr("viewer.seals.unclear");
        out.lines = {{who}, {i18n::tr(seal.state == Seal::State::Outdated ? "viewer.seals.outdated" : "viewer.seals.unreadable"), 2}};
        return out;
      default:
        out.head = seal.timeOnly ? i18n::tr("viewer.seals.time-only") : i18n::tr("viewer.seals.by", "name", name);
        if (!time.empty()) {
          out.lines.push_back({time});
        }
        out.lines.push_back(how == Sealed::Holds ? Line{i18n::tr("viewer.seals.holds")}
                                                 : Line{i18n::tr("viewer.seals.since", "what", whatChanged(seal)), 2});
        break;
      }
      if (!seal.reason.empty()) {
        out.lines.push_back({i18n::tr("viewer.seals.reason", "text", seal.reason)});
      }
      if (seal.trust == Seal::Trust::Vouched) {
        out.lines.push_back({i18n::tr(seal.valid ? "viewer.seals.vouched" : "viewer.seals.ran-out", "issuer", seal.issuer)});
      } else if (keys::known(seal.print)) {
        out.lines.push_back({i18n::tr("viewer.seals.known")});
      } else {
        out.lines.push_back({seal.issuer.empty() || seal.trust == Seal::Trust::Own ? i18n::tr("viewer.seals.unknown")
                                                                                   : i18n::tr("viewer.seals.unknown-issuer", "issuer", seal.issuer), 2});
        out.offersKnow = !seal.timeOnly;
      }
      out.offersBefore = !seal.changes.empty();
      return out;
    }

    float heightOf(const Told& t) {
      float h = line();
      for (const Line& l : t.lines) {
        h += Tokens::spaceP4 + small() * static_cast<float>(l.lines);
      }
      return h + (t.offersKnow || t.offersBefore ? Tokens::spaceP8 + Tokens::sizeControlS : 0.0F);
    }

    // The room a line really takes: two lines only for words that do not fit in one.
    int linesFor(const std::string& text) { return g_utf8_strlen(text.c_str(), -1) > 48 ? 2 : 1; }
  } // namespace

  void ViewerWindow::requestSeals() {
    if (std::exchange(m_sealsAsked, true)) {
      m_sealsStale = true;
      return;
    }
    const std::filesystem::path roots = keys::roots();
    const int fd = roots.empty() ? -1 : ::open(roots.c_str(), O_RDONLY | O_CLOEXEC);
    const auto answered = [this, generation = m_generation](const preview::HelperReply& reply) {
      if (generation != m_generation) {
        return;
      }
      m_sealsAsked = false;
      if (std::exchange(m_sealsStale, false)) {
        requestSeals();
        return;
      }
      std::vector<Seal> seals = reply.msg.op == preview::op::SealsReply && reply.data != nullptr ? readSeals(reply.data->bytes(), reply.msg.b)
                                                                                                 : std::vector<Seal>{};
      for (Seal& s : seals) {
        if (s.page && *s.page < m_model.pageCount()) {
          s.box = fromFile(*s.page, s.box);
        } else {
          s.page.reset();
        }
      }
      const Sealed was = standing(m_seals);
      const bool first = m_seals.empty();
      m_seals = std::move(seals);
      const Sealed now = standing(m_seals);
      if (now == was) {
        return;
      }
      kLog.info("{} seals, standing {}", m_seals.size(), static_cast<int>(now));
      rebuild(kCaption);
      if (first && now >= Sealed::Altered && m_toast) {
        const auto bad = std::ranges::find_if(m_seals, [now](const Seal& s) { return standing({s}) == now; });
        m_toast(now == Sealed::Broken ? i18n::tr("viewer.seals.broken-now") : i18n::tr("viewer.seals.altered-now", "name", nameOf(*bad)),
                i18n::tr("viewer.seals.show"), [this, alive = std::weak_ptr<bool>(m_alive)] {
                  if (!alive.expired()) {
                    openSeals(m_sealButton);
                  }
                });
      }
    };
    if (fd >= 0) {
      m_helper->request({.op = preview::op::Seals}, fd, answered);
      close(fd);
    } else {
      m_helper->request({.op = preview::op::Seals}, answered);
    }
  }

  const Seal* ViewerWindow::sealAt(std::size_t page, float x, float y) const {
    const auto it = std::ranges::find_if(m_seals, [&](const Seal& s) {
      return s.page == page && x >= s.box.x0 && x <= s.box.x1 && y >= s.box.y0 && y <= s.box.y1;
    });
    return it != m_seals.end() ? &*it : nullptr;
  }

  void ViewerWindow::showSealAt(std::size_t page, const RectF& box) {
    if (page >= m_markLayers.size() || m_markLayers[page] == nullptr) {
      return;
    }
    float x = 0.0F;
    float y = 0.0F;
    Node::absolutePosition(m_markLayers[page], x, y);
    const float zoom = m_model.zoom();
    openSeals(nullptr, LayoutRect{.x = x + box.x0 * zoom, .y = y + box.y0 * zoom,
                                  .width = std::max((box.x1 - box.x0) * zoom, (kInner + 2.0F * pad()) * m_window.uiScale()),
                                  .height = (box.y1 - box.y0) * zoom});
  }

  float ViewerWindow::sealsHeight() const {
    float h = 2.0F * pad();
    const std::size_t shown = std::min(m_seals.size(), kMost);
    for (std::size_t i = 0; i < shown; ++i) {
      Told t = told(m_seals[m_seals.size() - 1 - i]);
      for (Line& l : t.lines) {
        l.lines = std::min(l.lines, linesFor(l.text));
      }
      h += heightOf(t) + (i > 0 ? 2.0F * Tokens::spaceP12 + 1.0F : 0.0F);
    }
    return h;
  }

  void ViewerWindow::openSeals(const Node* anchor, std::optional<LayoutRect> at) {
    if (m_seals.empty() || (anchor == nullptr && !at)) {
      return;
    }
    if (m_toast) {
      m_toast({}, {}, {}); // it offered just this
    }
    const float width = kInner + 2.0F * pad();
    auto content = [this](float s) { return buildSeals(s); };
    const auto shown = [this, alive = std::weak_ptr<bool>(m_alive)](bool open) {
      if (!alive.expired() && m_sealButton != nullptr) {
        m_sealButton->setHoveredVisual(open);
      }
    };
    if (at) {
      m_window.openPopover(*at, width, sealsHeight(), content, AppPopover::Side::Below, shown);
    } else {
      m_window.openPopover(anchor, width, sealsHeight(), content, AppPopover::Side::Below, shown);
    }
  }

  std::unique_ptr<Node> ViewerWindow::buildSeals(float s) {
    auto panel = ui::column({.align = FlexAlign::Start, .gap = Tokens::spaceP12 * s, .padding = pad() * s, .fillWidth = true, .fillHeight = true});
    const float width = kInner * s;
    const std::size_t shown = std::min(m_seals.size(), kMost);
    for (std::size_t i = 0; i < shown; ++i) {
      const std::size_t index = m_seals.size() - 1 - i;
      const Seal& seal = m_seals[index];
      const Told t = told(seal);
      if (i > 0) {
        panel->addChild(ui::box({.fill = colorSpecFromRole(ColorRole::Separator), .width = width, .height = std::max(1.0F, 0.5F * s)}));
      }
      auto one = ui::column({.align = FlexAlign::Start, .gap = Tokens::spaceP4 * s, .width = width});
      const float side = Tokens::sizeSymbol + Tokens::spaceP8;
      auto head = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .height = line() * s});
      head->addChild(ui::glyph({.glyph = std::string(t.glyph), .glyphSize = Tokens::sizeSymbol * s, .color = colorSpecFromRole(t.color)}));
      head->addChild(ui::label({.text = t.head, .fontSize = Tokens::typeBody.size * s, .fontWeight = FontWeight::SemiBold,
                                .color = colorSpecFromRole(ColorRole::Label1), .maxWidth = (kInner - side) * s, .maxLines = 1,
                                .ellipsize = TextEllipsize::End}));
      one->addChild(std::move(head));
      for (const Line& l : t.lines) {
        const int lines = std::min(l.lines, linesFor(l.text));
        auto indented = ui::row({.align = FlexAlign::Start, .height = small() * static_cast<float>(lines) * s});
        indented->setPadding(0.0F, 0.0F, 0.0F, side * s);
        indented->addChild(ui::label({.text = l.text, .fontSize = Tokens::typeFootnote.size * s, .color = colorSpecFromRole(ColorRole::Label2),
                                      .maxWidth = (kInner - side) * s, .maxLines = lines, .ellipsize = TextEllipsize::End}));
        one->addChild(std::move(indented));
      }
      if (t.offersKnow || t.offersBefore) {
        auto steps = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .height = (Tokens::sizeControlS + Tokens::spaceP4) * s});
        steps->setPadding(Tokens::spaceP4 * s, 0.0F, 0.0F, side * s);
        const auto step = [&](const char* name, const char* tip, std::function<void()> run) {
          steps->addChild(ui::button({.text = i18n::tr(name), .fontSize = Tokens::typeFootnote.size * s, .variant = ButtonVariant::Tonal,
                                      .tooltip = i18n::tr(tip), .radius = Tokens::sizeControlS * s / 2.0F, .height = Tokens::sizeControlS * s,
                                      .onClick = [this, run = std::move(run)] { DeferredCall::callLaterIfAlive(m_alive, run); }}));
        };
        if (t.offersBefore) {
          step("viewer.seals.before", "viewer.seals.before-about", [this, index] { openAsSealed(index); });
        }
        if (t.offersKnow) {
          step("viewer.seals.know", "viewer.seals.know-about", [this, print = seal.print] {
            andromeda::runFileOpAsync(
                [print] { return keys::know(print, true); },
                [this, alive = std::weak_ptr<bool>(m_alive)](bool ok) {
                  if (alive.expired()) {
                    return;
                  }
                  if (!ok) {
                    if (m_toast) {
                      m_toast(i18n::tr("viewer.seals.not-known"), {}, {});
                    }
                    return;
                  }
                  if (m_window.popoverOpen() && m_sealButton != nullptr) {
                    m_window.resizePopover(m_sealButton, kInner + 2.0F * pad(), sealsHeight());
                  } else {
                    m_window.closePopover();
                  }
                }
            );
          });
        }
        one->addChild(std::move(steps));
      }
      panel->addChild(std::move(one));
    }
    return panel;
  }

  // The older file is inside this one: it opens beside it, from a copy that goes with the others in the cache.
  void ViewerWindow::openAsSealed(std::size_t index) {
    m_window.closePopover();
    std::error_code ec;
    const std::filesystem::path folder = std::filesystem::path(g_get_user_cache_dir()) / "andromeda" / "viewer" / "sealed";
    std::filesystem::create_directories(folder, ec);
    std::filesystem::permissions(folder, std::filesystem::perms::owner_all, ec);
    const std::filesystem::path target = folder / (i18n::tr("viewer.seals.before-name", "name", m_path.stem().string()) + ".pdf");
    const auto file = NewFile::at(target);
    if (!file) {
      return;
    }
    m_helper->request({.op = preview::op::SealBefore, .a = static_cast<std::uint32_t>(index)}, file->fd(),
                      [this, file, target, alive = std::weak_ptr<bool>(m_alive)](const preview::HelperReply& reply) {
                        NewFile::finish(file, reply.msg.op == preview::op::Saved, [this, target, alive](bool ok) {
                          if (!alive.expired() && ok && m_compareWith) {
                            m_compareWith(target);
                          }
                        });
                      });
  }

  // ---- a new one ----

  void ViewerWindow::sealDocument() {
    if (m_mode != Mode::Pdf) {
      return;
    }
    if (wordOf(m_tool) != Word::Sign) {
      setWord(Word::Sign);
    }
    // The one empty box for a signature, when the form has one.
    const auto empty = [this](const Field& f) { return f.kind == Field::Kind::Signature && f.open() && f.value.empty(); };
    const auto only = std::ranges::find_if(m_fields, empty);
    beginSeal(only != m_fields.end() && std::ranges::count_if(m_fields, empty) == 1 ? std::optional(only->id) : std::nullopt);
  }

  void ViewerWindow::beginSeal(std::optional<std::uint32_t> field) {
    finishTyping();
    m_sealField = field;
    const auto show = [this] {
      DeferredCall::callLaterIfAlive(m_alive, [this] {
        if (!m_sealView) {
          return;
        }
        if (m_signatures && m_window.popoverOpen()) {
          const bool same = m_signatures->page == Signatures::Page::Seal;
          m_signatures->page = Signatures::Page::Seal;
          const auto [width, height] = signaturesSize();
          m_window.resizePopover(signaturesAnchor(), width, height, same ? AppPopover::Content::Same : AppPopover::Content::Replaced);
        } else {
          openSignatures(m_sealField, true);
        }
      });
    };
    m_sealView = std::make_unique<SealView>(SealView::Host{
        .window = &m_window, .helper = [this] { return m_helper.get(); }, .chooser = [this] { return m_chooser ? m_chooser() : nullptr; },
        .path = m_path, .look = [this] { return sealLook(); }, .changed = show, .close = [this] { m_window.closePopover(); },
        .back =
            [this] {
              if (m_signatures) {
                m_signatures->page = m_signatures->saved.empty() ? Signatures::Page::Draw : Signatures::Page::Choose;
                resizeSignatures();
              }
            },
        .toast =
            [this, alive = std::weak_ptr<bool>(m_alive)](std::string text, std::string action, std::function<void()> run) {
              if (!alive.expired() && m_toast) {
                m_toast(std::move(text), std::move(action), std::move(run));
              }
            },
        .open =
            [this](const std::filesystem::path& path) {
              if (m_openBeside) {
                m_openBeside(path);
              }
            },
        .saved =
            [this, depth = holdDepth(), generation = m_generation] {
              if (generation == m_generation) {
                m_copiedDepth = *depth; // all of it is in the sealed copy
              }
            }});
    show();
  }

  // In an empty box of the form the signature shows with a line under it; under one that is on the page already, the
  // line alone; without either the seal shows nowhere on the pages.
  SealLook ViewerWindow::sealLook() {
    SealLook look;
    const Field* box = m_sealField ? fieldById(*m_sealField) : nullptr;
    if (box != nullptr && box->kind == Field::Kind::Signature && box->value.empty()) {
      if (box->place()) {
        look.page = box->page;
        look.box = toFile(box->page, box->box);
      } else {
        look.field = box->id;
      }
      look.alone = signedAt(*box);
      if (!look.alone) {
        if (const auto saved = annot::signatures(); !saved.empty()) {
          if (auto image = annot::loadSignature(saved.front())) {
            const annot::Signature upright = annot::turned(*image, -m_model.turns().of(box->page));
            look.width = upright.width;
            look.height = upright.height;
            look.pixels = upright.pixels;
          }
        }
      }
      return look;
    }
    for (std::size_t page = m_marks.size(); page-- > 0;) {
      const auto& marks = m_marks[page].marks;
      const auto signature = std::ranges::find_if(marks.rbegin(), marks.rend(), [](const Mark& m) { return m.kind == preview::kAnnotStamp; });
      if (signature != marks.rend()) {
        const RectF& r = signature->area;
        look.page = page;
        look.alone = true;
        const RectF whole = m_model.pageBox(page);
        const float wide = std::max(r.x1 - r.x0, kLineWide);
        const float left = std::max(0.0F, std::min(r.x0, (whole.x1 - whole.x0) / m_model.zoom() - wide));
        look.box = toFile(page, RectF{left, r.y1, left + wide, r.y1 + kLineUnder});
        break;
      }
    }
    return look;
  }

} // namespace viewer
