#include "viewer_tabs.h"
#include "comparison.h"
#include "keep_reading.h"
#include "many_copies.h"
#include "new_scans.h"

#include "protocols/uri.h"
#include "app/app_loop.h"
#include "app/app_window.h"
#include "app/file_chooser.h"
#include "core/deferred_call.h"
#include "core/input/key_modifiers.h"
#include "core/input/cursor_shape.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "i18n/i18n.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/context_menu.h"
#include "ui/controls/flex.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "protocols/dwindle_tree.h"
#include "viewer_window.h"
#include "wayland/drag_and_drop.h"
#include "wayland/wayland_connection.h"
#include "tokens/sidebar.h"
#include "tokens/split.h"
#include "tokens/viewer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <gio/gio.h>
#include <linux/input-event-codes.h>
#include <sstream>

namespace viewer {

  // On the row of a document with changes that are in no file yet. It leaves the list with its row.
  class UnsavedDot final : public Box {
  public:
    UnsavedDot(const std::shared_ptr<std::vector<UnsavedDot*>>& all, std::uint64_t of) : document(of), m_all(all) { all->push_back(this); }
    ~UnsavedDot() override {
      if (const auto all = m_all.lock()) {
        std::erase(*all, this);
      }
    }
    const std::uint64_t document;

  private:
    std::weak_ptr<std::vector<UnsavedDot*>> m_all;
  };

  namespace {

    constexpr auto kToastTime = std::chrono::seconds(5);

    // A Documents row: glyph and ellipsized name; also the drag ghost of a document row.
    std::unique_ptr<Flex> documentRow(std::string glyph, std::string text, bool on, ColorRole ink, ColorSpec fill,
                                      float width, float s) {
      auto r = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .fill = fill,
                        .radius = Style::scaledRadius(Tokens::componentSidebarRowRadius, s),
                        .width = width, .height = Tokens::componentSidebarRow * s});
      r->setPadding(0.0F, Tokens::spaceP8 * s);
      r->addChild(ui::glyph({.glyph = std::move(glyph), .glyphSize = Tokens::sizeSymbolInline * s,
                             .color = colorSpecFromRole(ColorRole::Label2)}));
      r->addChild(ui::label({.text = std::move(text), .fontSize = Style::fontSizeCaption * s,
                             .fontWeight = on ? FontWeight::SemiBold : FontWeight::Normal,
                             .color = colorSpecFromRole(ink), .maxLines = 1, .ellipsize = TextEllipsize::End,
                             .flexGrow = 1.0F}));
      return r;
    }

  } // namespace

  ViewerTabs::ViewerTabs(AppLoop& loop, AppWindow& window, StateStore& state, TextShared& text, FileWatcher& files)
      : m_loop(loop), m_window(window), m_state(state), m_text(text), m_files(files), m_split(window, splitCallbacks()),
        m_toast(window.animations(), [this] { m_window.invalidate(); }, [this] { syncToast(); }) {
    // A job that ends gives its room to the other shown documents' queues.
    m_budget.released = [this](ViewerWindow* from) {
      DeferredCall::callLater([this, from, alive = std::weak_ptr<bool>(m_alive)] {
        if (alive.expired()) {
          return;
        }
        for (const std::uint64_t id : m_set.visible()) {
          if (ViewerWindow* doc = m_docs.at(id).get(); doc != from) {
            doc->resume();
          }
        }
      });
    };
    m_window.setContentBuilder([this](Renderer& renderer, float width, float height) {
      return build(renderer, width, height);
    });
    m_window.setHeaderAccessoryBuilder([this]() -> std::unique_ptr<Node> {
      ViewerWindow* tab = active() != nullptr ? active() : m_blank.get();
      auto caption = tab != nullptr ? tab->buildCaption() : ui::row({});
      m_caption = caption.get();
      return caption;
    });
    m_window.setHeaderLeadBuilder([this] { return active() != nullptr ? active()->buildHistory() : nullptr; });
    // Page, zoom and tools keep their width; the title ellipsizes first.
    m_window.setHeaderAccessoryWidths([this](Renderer& renderer) {
      // The children, not the row: fit() sets the row's minimum width.
      auto* row = dynamic_cast<Flex*>(m_caption);
      if (row == nullptr) {
        return AppWindow::HeaderAccessoryWidths{};
      }
      float width = 0.0F;
      int shown = 0;
      for (const auto& child : row->children()) {
        if (child->visible() && child->participatesInLayout()) {
          width += child->measure(renderer, {}).width;
          ++shown;
        }
      }
      if (shown > 1) {
        width += row->gap() * static_cast<float>(shown - 1);
      }
      return AppWindow::HeaderAccessoryWidths{.floor = width, .keep = width};
    });
    m_window.setSidebarBuilder([this](Renderer& renderer, float width, float /*height*/) {
      return buildSidebar(renderer, width);
    });
    m_window.setSidebarSections(
        [this] { return active() != nullptr ? active()->sidebarSections() : SidebarSections{}; },
        [this](std::size_t section) {
          if (ViewerWindow* tab = active()) {
            tab->chooseSection(section);
          }
        }
    );
    m_window.setSidebarDocked(false);
    m_window.setKeyHandler([this](const KeyboardEvent& event) {
      ViewerWindow* tab = active();
      return tab != nullptr && tab->onKey(event);
    });
    // A new content size keeps the scene: the slot's size moves to the split, which sizes the lone pane or the cards.
    m_window.setContentSizeCallback([this](float width, float height) {
      if (ViewerWindow* tab = active()) {
        tab->syncFindButton();
        tab->fitButtons(width);
      }
      m_split.resize(width, height);
      m_toast.resize(width, height);
      if (!m_split.split() && active() != nullptr) {
        m_docs.at(*m_set.focused())->followSize(width, height);
      }
    });
    m_window.setLayoutCallback([this] {
      if (m_window.contentSizeMoving() || m_refill) {
        return;
      }
      if (!m_split.split() && active() != nullptr) {
        const auto [width, height] = m_window.contentSize();
        settlePane(*m_set.focused(), width, height);
        return;
      }
      for (const auto& [id, r] : m_split.contentRects()) {
        settlePane(id, r.width, r.height);
      }
    });
    m_window.setCloseGuard([this] {
      if (!firstUnsaved()) {
        return true;
      }
      continueClose();
      return false;
    });
    // A network drive sends no events for what another machine wrote.
    m_window.setActiveCallback([this](bool active) {
      if (active) {
        for (auto& [id, doc] : m_docs) {
          doc->checkFile();
        }
      }
    });
  }

  ViewerTabs::~ViewerTabs() {
    m_window.setActiveCallback({});
    m_toast.close();
    if (m_dropSurface != nullptr) {
      if (DragAndDrop* dnd = m_loop.wayland().dragAndDrop()) {
        dnd->clearTarget(m_dropSurface);
      }
    }
  }

  void ViewerTabs::registerDropTarget() {
    wl_surface* surface = m_window.wlSurface();
    DragAndDrop* dnd = m_loop.wayland().dragAndDrop();
    if (surface == nullptr || dnd == nullptr || surface == m_dropSurface) {
      return;
    }
    m_dropSurface = surface;
    dnd->setAcceptedTypes({uri::kUriListMime});
    dnd->setTarget(surface, {
        .enter = [](const std::vector<std::string>&) { return true; },
        .motion = [this](float x, float y) -> std::uint32_t {
          if (ViewerWindow* tab = active()) {
            (void)tab->aimFiles(x, y);
          }
          return DragAndDrop::Copy;
        },
        .leave = [this] {
          if (ViewerWindow* tab = active()) {
            tab->endAim();
          }
        },
        .drop =
            [this](float x, float y, std::uint32_t, const std::string& mime, std::string data, DropTarget::Done done) {
              if (mime != uri::kUriListMime) return done(false);
              std::istringstream lines(data);
              std::vector<std::filesystem::path> paths;
              for (std::string line; std::getline(lines, line);) {
                if (!line.empty() && line.back() == '\r') {
                  line.pop_back();
                }
                if (line.empty() || line.front() == '#') {
                  continue;
                }
                if (const auto path = uri::pathFromFileUri(line)) {
                  paths.emplace_back(*path);
                }
              }
              if (paths.empty() || !openDropped) return done(false);
              if (ViewerWindow* tab = active(); tab != nullptr && tab->dropFiles(paths, x, y)) {
                if (done.take()) done(true);
                return;
              }
              if (done.take()) done(openDropped(paths));
            },
    });
  }

  std::vector<OpenPdf> ViewerTabs::pdfsBeside(std::uint64_t id) const {
    std::vector<OpenPdf> out;
    for (const std::uint64_t other : m_set.tabs()) {
      if (other != id && m_docs.at(other)->holdsPdf()) {
        out.push_back(m_docs.at(other)->asOpenPdf());
      }
    }
    return out;
  }

  std::optional<std::uint64_t> ViewerTabs::reuse(const std::filesystem::path& path, FileId file,
                                                 const DocumentGroup& group) {
    const auto existing = m_set.findFile(file, [this](std::uint64_t id) { return m_docs.at(id)->identity(); });
    if (!existing) {
      return existing;
    }
    ViewerWindow& tab = *m_docs.at(*existing);
    if (tab.failed() || (tab.identity() != file && !tab.unsaved())) {
      tab.open(path, file, group); // asks for its own parts
    } else if (group.size() > 1) {
      tab.setPhotoSet(group);
      schedulePane(*existing, ViewerWindow::kPages | ViewerWindow::kCaption);
    }
    return existing;
  }

  std::uint64_t ViewerTabs::add(const std::filesystem::path& path, std::optional<FileId> file, const DocumentGroup& group, bool later) {
    auto tab = std::make_unique<ViewerWindow>(m_loop, m_window, m_state, m_budget, m_text, m_files);
    const std::uint64_t id = m_nextId++;
    tab->setTitleChanged([this] { updateTitle(); });
    tab->setRebuild([this, id](unsigned parts) { schedulePane(id, parts); });
    tab->setToast([this](std::string text, std::string actionLabel, std::function<void()> action) {
      showToast(std::move(text), std::move(actionLabel), std::move(action));
    });
    tab->setPagesFrom([this, id] { return pdfsBeside(id); }, chooser);
    tab->setOpenBeside([this, alive = std::weak_ptr<bool>(m_alive)](const std::filesystem::path& beside) {
      if (!alive.expired() && openDropped) {
        openDropped({beside});
      }
    });
    tab->setCompareWith([this, id, alive = std::weak_ptr<bool>(m_alive)](const std::filesystem::path& older) {
      if (!alive.expired() && m_docs.contains(id)) {
        compare(tabFor(older), id);
      }
    });
    tab->setGoTo([this, id](const std::filesystem::path& there) {
      const auto file = FileId::read(there);
      const auto other = file ? m_set.findFile(*file, [this](std::uint64_t one) { return m_docs.at(one)->identity(); }) : std::nullopt;
      if (!other || *other == id) {
        return false;
      }
      DeferredCall::callLaterIfAlive(m_alive, [this, id, there = *other] {
        if (m_docs.contains(there)) {
          select(there);
          closeRows({id});
        }
      });
      return true;
    });
    tab->setMakePdf([this](const DocumentGroup& pictures) { newFromScans(pictures, false); });
    tab->setOpened([this, id] {
      if (m_comparison && (&m_comparison->side(0) == m_docs.at(id).get() || &m_comparison->side(1) == m_docs.at(id).get())) {
        m_comparison->again();
      }
      syncCompareLater();
    });
    later ? tab->openLater(path, file, group) : tab->open(path, file, group);
    if (ViewerWindow* old = active() != nullptr ? active() : m_blank.get()) {
      old->detach();
    }
    if (m_set.tabs().empty() && !m_immersive) {
      m_window.setSidebarDocked(true);
    }
    m_docs.emplace(id, std::move(tab));
    m_set.apply(tab_event::Open{id});
    changed();
    return id;
  }

  void ViewerTabs::textSettingsChanged() {
    for (auto& [id, doc] : m_docs) {
      doc->textSettingsChanged();
    }
  }

  void ViewerTabs::textDropped(const std::vector<TextKey>& keys) {
    for (auto& [id, doc] : m_docs) {
      doc->textDropped(keys);
    }
  }

  ViewerWindow* ViewerTabs::active() const {
    const auto id = m_set.focused();
    return id ? m_docs.at(*id).get() : nullptr;
  }

  std::optional<std::uint64_t> ViewerTabs::idOf(const ViewerWindow* tab) const {
    const auto it = std::ranges::find_if(m_docs, [tab](const auto& d) { return d.second.get() == tab; });
    return it != m_docs.end() ? std::optional(it->first) : std::nullopt;
  }

  void ViewerTabs::select(std::uint64_t id) {
    ViewerWindow* old = active();
    const auto* split = m_set.splitOf(id);
    const bool inPlace = m_split.split() && split != nullptr && m_set.focused() && split == m_set.splitOf(*m_set.focused());
    if (m_set.focused() == id || !m_set.apply(tab_event::Focus{id})) {
      return;
    }
    // A pane of the shown split: the ring, caption tools and sidebar move; no pane rebuilds.
    if (inPlace) {
      old->blur();
      m_split.setFocused(id, true);
      updateTitle();
      m_window.rebuildSidebar();
      return;
    }
    old->detach();
    changed();
  }

  void ViewerTabs::step(int direction) {
    const auto& tabs = m_set.tabs();
    if (tabs.size() < 2) {
      return;
    }
    const auto n = static_cast<long>(tabs.size());
    const auto at = static_cast<long>(std::ranges::find(tabs, *m_set.focused()) - tabs.begin());
    select(tabs[static_cast<std::size_t>(((at + direction) % n + n) % n)]);
  }

  void ViewerTabs::closeActive() {
    if (const auto id = m_set.focused()) {
      closeRows({*id});
    }
  }

  // A snapshot, so a delayed Save cannot close a newly opened document.
  // Cancel drops the continuation and leaves the remaining tabs alone.
  void ViewerTabs::closeRows(std::vector<std::uint64_t> rows) {
    while (!rows.empty()) {
      const auto id = rows.back();
      rows.pop_back();
      auto it = m_docs.find(id);
      if (it == m_docs.end()) {
        continue;
      }
      if (it->second->losesWork()) {
        it->second->askSaveBeforeClose([this, id, rows = std::move(rows), alive = std::weak_ptr<bool>(m_alive)] {
          if (alive.expired() || !m_docs.contains(id)) {
            return;
          }
          const bool last = m_docs.size() == 1;
          remove(id);
          if (!last) {
            closeRows(rows);
          }
        });
        return;
      }
      const bool last = m_docs.size() == 1;
      remove(id);
      if (last) {
        return;
      }
    }
  }

  std::optional<std::uint64_t> ViewerTabs::firstUnsaved() const {
    const auto& tabs = m_set.tabs();
    const auto it = std::ranges::find_if(tabs, [this](std::uint64_t id) { return m_docs.at(id)->losesWork(); });
    return it != tabs.end() ? std::optional(*it) : std::nullopt;
  }

  void ViewerTabs::continueClose() {
    const auto unsaved = firstUnsaved();
    if (!unsaved) {
      m_window.finishClose();
      return;
    }
    select(*unsaved);
    ViewerWindow* tab = m_docs.at(*unsaved).get();
    tab->askSaveBeforeClose([this, tab, alive = std::weak_ptr<bool>(m_alive)] {
      if (alive.expired()) {
        return;
      }
      // Answered: this tab no longer holds the window open; the next unsaved one asks.
      if (const auto id = idOf(tab)) {
        if (m_set.tabs().size() > 1) {
          remove(*id);
        } else {
          m_window.finishClose();
          return;
        }
      }
      continueClose();
    });
  }

  void ViewerTabs::remove(std::uint64_t id) {
    if (m_set.tabs().size() <= 1) {
      m_window.finishClose();
      return;
    }
    if (m_comparison && (idOf(&m_comparison->side(0)) == id || idOf(&m_comparison->side(1)) == id)) {
      dropComparison();
    }
    m_split.noteClosing(id);
    m_set.apply(tab_event::Close{id});
    m_docs.at(id)->unfollow();
    m_closed.push_back(std::move(m_docs.extract(id).mapped()));
    changed();
  }

  void ViewerTabs::changed() {
    updateTitle();
    syncCompareLater();
    DeferredCall::callLaterIfAlive(m_alive, [this] {
      for (const std::uint64_t id : m_set.visible()) {
        m_docs.at(id)->wake();
      }
    });
    // A split and a lone document differ in the window's frame (its header and card): the window rebuilds and fills the slot.
    if (const bool cards = m_set.visible().size() > 1; cards != m_window.contentCards()) {
      m_window.setContentCards(cards);
      return;
    }
    if (m_slot == nullptr) { // the never-opened document's message fills the content
      m_window.requestRebuild();
      return;
    }
    if (std::exchange(m_refill, true)) {
      return;
    }
    // After the event that asked: its handler may run in an area this removes.
    DeferredCall::callLaterIfAlive(m_alive, [this] {
      if (m_refill && m_slot != nullptr) {
        refill();
      }
    });
  }

  void ViewerTabs::refill() {
    m_window.rebuildHeaderAccessory();
    m_window.updateInPlace([this](Renderer& renderer) {
      std::vector<std::unique_ptr<Node>> removed;
      m_toast.detach(); // its capsule leaves with the other children
      while (!m_slot->children().empty()) {
        removed.push_back(m_slot->removeChild(m_slot->children().back().get()));
      }
      m_window.input().forgetDetached(); // while the removed areas still live
      removed.clear();
      const auto [width, height] = m_window.contentSize();
      fillSlot(renderer, width, height);
      m_toast.attach(*m_slot, renderer, m_window.uiScale(), width, height);
      m_slot->markLayoutDirty();
    });
    m_window.rebuildSidebar();
    if (!m_refill) { // else the window builds its whole scene again, and build() drops them
      m_closed.clear();
    }
  }

  void ViewerTabs::fillSlot(Renderer& renderer, float width, float height) {
    m_refill = false;
    for (const std::uint64_t id : m_set.visible()) {
      m_pendingPanes.erase(id); // built here from the same state
    }
    m_split.fill(renderer, m_slot, width, height, m_set.visible(), *m_set.focused(), m_window.contentCards());
    if (!m_split.split()) {
      return;
    }
    for (const std::uint64_t id : m_set.visible()) {
      const ViewerWindow& doc = *m_docs.at(id);
      m_split.setCaption(id, doc.title(), doc.unsaved() ? i18n::tr("viewer.tabs.edited") : "", colorSpecFromRole(ColorRole::Label2));
    }
    m_split.fitCaptions(renderer);
  }

  void ViewerTabs::clickRow(std::uint64_t id) {
    const auto focused = m_set.focused();
    if ((m_loop.wayland().keyboardModifiers() & KeyMod::Ctrl) == 0U || !focused || id == *focused) {
      select(id);
      return;
    }
    if (m_set.splitOf(id) != nullptr && m_set.splitOf(id) == m_set.splitOf(*focused)) {
      leave(id);
      return;
    }
    if (canJoin(id)) {
      join(id, std::nullopt);
      return;
    }
    select(id);
  }

  bool ViewerTabs::canJoin(std::uint64_t id) const {
    const auto focused = m_set.focused();
    if (!focused || id == *focused || m_set.splitOf(id) != nullptr) {
      return false;
    }
    const auto* split = m_set.splitOf(*focused);
    return split == nullptr || split->size() < kMaxPanes;
  }

  void ViewerTabs::join(std::uint64_t id, const std::optional<ui::SplitDrop>& drop) {
    const std::uint64_t target = drop ? drop->target : *m_set.focused();
    ViewerWindow* old = active();
    if (!m_set.apply(tab_event::Join{.target = target, .joining = id, .before = drop && drop->before})) {
      return;
    }
    m_split.pendJoin({.target = target, .joining = id, .edge = drop ? drop->edge : 0U},
                     drop ? std::optional(drop->rect) : std::nullopt);
    old->detach();
    changed();
  }

  void ViewerTabs::leave(std::uint64_t id) {
    if (m_set.apply(tab_event::Leave{id})) {
      changed();
    }
  }

  std::uint64_t ViewerTabs::tabFor(const std::filesystem::path& path) {
    const auto file = FileId::read(path);
    const auto open = file ? reuse(path, *file, {path}) : std::nullopt;
    return open ? *open : add(path, file, {path});
  }

  void ViewerTabs::newFromScans(const std::vector<std::filesystem::path>& pictures, bool folder) {
    if (m_newScans || pictures.empty()) {
      return;
    }
    if (pictures.size() > 1) {
      showToast(i18n::tr("viewer.scans.making", "count", pictures.size()), {}, {});
    }
    m_newScans = std::make_unique<NewScans>(m_loop, pictures, NewScans::place(pictures, folder), [this](const std::filesystem::path& path, std::size_t left) {
      DeferredCall::callLater([old = std::shared_ptr<NewScans>(std::move(m_newScans))] {}); // it is what called this
      if (path.empty()) {
        showToast(i18n::tr("viewer.scans.failed"), {}, {});
        return;
      }
      const std::uint64_t id = add(path, FileId::read(path), {path});
      m_docs.at(id)->cleanWhenOpen();
      select(id);
      if (left > 0) {
        showToast(i18n::tr(left == 1 ? "viewer.scans.left-one" : "viewer.scans.left", "count", left), {}, {});
      }
    });
    m_newScans->start();
  }

  bool ViewerTabs::canChangeAll() const {
    return std::ranges::count_if(m_set.tabs(), [this](std::uint64_t id) { return m_docs.at(id)->holdsPdf(); }) > 1;
  }

  void ViewerTabs::changeAll() {
    if (!m_manyCopies) {
      m_manyCopies = std::make_unique<ManyCopies>(ManyCopies::Host{
          .loop = &m_loop,
          .window = &m_window,
          .items =
              [this] {
                std::vector<ManyCopies::Item> items;
                for (const std::uint64_t id : m_set.tabs()) {
                  if (ViewerWindow& doc = *m_docs.at(id); doc.holdsPdf()) {
                    OpenPdf pdf = doc.asOpenPdf();
                    items.push_back({.name = pdf.path.filename().string(), .path = pdf.path, .sealed = doc.sealed(), .unlocked = doc.unlocked(), .copy = std::move(pdf.copy)});
                  }
                }
                return items;
              },
          .anchor = [this]() -> const Node* { return m_manyRow != nullptr ? m_manyRow : m_slot; },
          .toast = [this](std::string text, std::string action, std::function<void()> run) { showToast(std::move(text), std::move(action), std::move(run)); }});
    }
    m_manyCopies->open();
  }

  void ViewerTabs::compareByTime(std::uint64_t a, std::uint64_t b) {
    const auto time = [this](std::uint64_t id) {
      const auto file = m_docs.at(id)->identity();
      return file ? file->mtimeNs : 0;
    };
    time(b) < time(a) ? compare(b, a) : compare(a, b);
  }

  void ViewerTabs::compare(std::uint64_t older, std::uint64_t newer) {
    if (older == newer) {
      showToast(i18n::tr("viewer.compare.itself"), {}, {});
      return;
    }
    dropComparison();
    m_toCompare = {older, newer};
    if (const auto* split = m_set.splitOf(newer); split != nullptr && split == m_set.splitOf(older)) {
      select(newer);
      syncCompareLater();
      return;
    }
    if (ViewerWindow* old = active()) {
      old->detach();
    }
    m_set.apply(tab_event::Leave{older});
    m_set.apply(tab_event::Leave{newer});
    m_set.apply(tab_event::Join{.target = newer, .joining = older, .before = true});
    m_set.apply(tab_event::Focus{newer});
    m_split.pendJoin({.target = newer, .joining = older, .edge = andromeda::tiling::EdgeLeft}, std::nullopt);
    changed();
  }

  void ViewerTabs::compareWith() {
    const auto id = m_set.focused();
    if (!id || !active()->isPdf()) {
      return;
    }
    const std::vector<std::uint64_t> shown = m_set.visible();
    if (shown.size() == 2 && m_docs.at(shown[0])->isPdf() && m_docs.at(shown[1])->isPdf()) {
      compare(shown[0], shown[1]);
      return;
    }
    desk::FileChooser* dialog = chooser ? chooser() : nullptr;
    if (dialog == nullptr) {
      return;
    }
    m_window.exportHandle([this, dialog, id = *id, alive = std::weak_ptr<bool>(m_alive)](const std::string& parent) {
      if (alive.expired()) {
        return;
      }
      dialog->openFile(parent, i18n::tr("viewer.compare.choose"), [this, id, alive](std::optional<std::filesystem::path> path) {
        if (!alive.expired() && path && m_docs.contains(id)) {
          compareByTime(tabFor(*path), id);
        }
      });
    });
  }

  void ViewerTabs::dropComparison() {
    if (!m_comparison) {
      return;
    }
    const std::array docs{&m_comparison->side(0), &m_comparison->side(1)};
    m_comparison.reset();
    for (ViewerWindow* doc : docs) {
      doc->comparisonChanged();
    }
  }

  void ViewerTabs::endCompare() {
    dropComparison();
    syncCompare();
  }

  void ViewerTabs::stepChange(int by) {
    if (m_comparison) {
      m_comparison->step(by);
    }
  }

  void ViewerTabs::syncCompareLater() {
    DeferredCall::callLaterIfAlive(m_alive, [this] { syncCompare(); });
  }

  void ViewerTabs::syncCompare() {
    const auto beside = [this](std::uint64_t a, std::uint64_t b) { return m_set.splitOf(a) != nullptr && m_set.splitOf(a) == m_set.splitOf(b); };
    if (m_comparison) {
      const auto older = idOf(&m_comparison->side(0));
      const auto newer = idOf(&m_comparison->side(1));
      if (!older || !newer || !beside(*older, *newer)) {
        dropComparison();
      }
    }
    if (m_toCompare) {
      const auto [older, newer] = *m_toCompare;
      if (!m_docs.contains(older) || !m_docs.contains(newer) || !beside(older, newer)) {
        m_toCompare.reset();
      } else if (m_docs.at(older)->isPdf() && m_docs.at(newer)->isPdf()) {
        m_toCompare.reset();
        m_comparison = std::make_unique<Comparison>(m_loop, *m_docs.at(older), *m_docs.at(newer), [this] { endCompare(); });
      }
    }
    const std::vector<std::uint64_t> shown = m_set.visible();
    const bool two = !m_comparison && !m_toCompare && shown.size() == 2 && m_docs.at(shown[0])->isPdf() && m_docs.at(shown[1])->isPdf();
    for (const auto& [id, doc] : m_docs) {
      // The left one is taken for the older: so they were put.
      doc->setCompareOffer(two && id == shown[1] ? std::function<void()>([this, older = shown[0], newer = id] {
        DeferredCall::callLaterIfAlive(m_alive, [this, older, newer] {
          if (m_docs.contains(older) && m_docs.contains(newer)) {
            compare(older, newer);
          }
        });
      }) : nullptr);
    }
  }

  void ViewerTabs::schedulePane(std::uint64_t id, unsigned parts) {
    const auto [pending, inserted] = m_pendingPanes.try_emplace(id, parts);
    pending->second |= parts;
    if (!inserted) {
      return;
    }
    // After the event that asked: its handler may run in an area of the pane that the rebuild removes.
    DeferredCall::callLaterIfAlive(m_alive, [this, id] {
      const auto due = m_pendingPanes.extract(id);
      if (!due.empty() && m_docs.contains(id) && !m_refill) {
        rebuildPane(id, due.mapped());
      }
    });
  }

  void ViewerTabs::rebuildPane(std::uint64_t id, unsigned parts) {
    if (!std::ranges::contains(m_set.visible(), id)) {
      return;
    }
    const bool focused = m_set.focused() == id;
    if (focused && (parts & ViewerWindow::kCaption) != 0) {
      if (m_split.split()) {
        m_split.repaintFocus();
      } else {
        m_window.rebuildHeaderAccessory();
      }
    }
    if ((parts & ViewerWindow::kPages) != 0) {
      ViewerWindow& doc = *m_docs.at(id);
      doc.retainNoteEditor();
      if (!m_split.rebuildContent(id)) {
        m_window.requestRebuild(); // the scene has no pane for it yet
        return;
      }
      doc.onLayout(focused);
    }
    if (focused && (parts & ViewerWindow::kSidebar) != 0) {
      m_window.rebuildSidebar();
    }
  }

  void ViewerTabs::settlePane(std::uint64_t id, float width, float height) {
    if (!m_docs.contains(id)) {
      return; // closed; its pane leaves the scene with the refill
    }
    ViewerWindow& doc = *m_docs.at(id);
    doc.resizeUnlock(width, height);
    // An image shows in a node that SplitView sizes; a card's content keeps the size it was built at.
    const bool follows = !m_split.split() && !doc.widthBound();
    if (!follows && (doc.builtWidth() != width || doc.builtHeight() != height)) {
      doc.resizePane(width);
    } else {
      if (follows) {
        doc.showWidth(m_window.contentRect().width);
      }
      doc.onLayout(m_set.focused() == id);
    }
  }

  void ViewerTabs::focusPane(float dx, float dy) {
    if (const auto id = m_split.paneInDirection(dx, dy)) {
      select(*id);
    }
  }

  void ViewerTabs::rowDrag(std::uint64_t id, bool drop, float sceneX, float sceneY) {
    if (!m_docs.contains(id)) {
      drop = true; // the document closed while it dragged: end the drag with no target
    }
    const auto focused = m_set.focused();
    const auto aim = m_docs.contains(id) && focused ? m_split.dropAt(*focused, sceneX, sceneY) : std::nullopt;
    const auto target = aim && canJoin(id) ? aim : std::nullopt;
    const auto* into = focused ? m_set.splitOf(*focused) : nullptr;
    const bool full = aim && m_set.splitOf(id) == nullptr && into != nullptr && into->size() >= kMaxPanes;
    const float s = m_window.uiScale();
    if (!drop && !m_dragGhost) {
      m_window.setDragGhost(documentRow("file", m_docs.at(id)->title(), false, ColorRole::Label1,
                                        colorSpecFromRole(ColorRole::SolidRegular), m_rowWidth, s));
      m_dragGhost = true;
    }
    if (!drop) {
      m_window.moveDragGhost(sceneX - Tokens::spaceP16 * s, sceneY - Tokens::componentSidebarRow * s / 2.0F);
    } else if (std::exchange(m_dragGhost, false)) {
      m_window.clearDragGhost();
    }
    SplitView::DropHint hint;
    if (!drop && target) {
      hint = target->rect;
    } else if (!drop && full) {
      hint = SplitView::DropRefusal{i18n::tr("viewer.tabs.split-full", "count", std::to_string(kMaxPanes))};
    }
    m_split.showDropPreview(hint);
    if (target && drop) {
      join(id, target);
    }
  }

  void ViewerTabs::openRowMenu(std::uint64_t id, float sceneX, float sceneY) {
    enum : std::int32_t { kSplit = 1, kCompare, kCompareWith, kLeave, kClose, kOthers };
    std::vector<ContextMenuControlEntry> entries{{.id = kSplit, .label = i18n::tr("viewer.tabs.split"), .enabled = canJoin(id)}};
    if (m_docs.at(id)->holdsPdf()) {
      // The row of the document that shows has none to be compared with but one that is chosen.
      const bool shown = m_set.focused() == id;
      entries.push_back({.id = shown ? kCompareWith : kCompare, .label = i18n::tr(shown ? "viewer.commands.compare" : "viewer.tabs.compare"),
                         .enabled = shown || active()->isPdf()});
    }
    if (m_set.splitOf(id) != nullptr) {
      entries.push_back({.id = kLeave, .label = i18n::tr("viewer.tabs.leave-split")});
    }
    entries.push_back({.id = kClose, .label = i18n::tr("viewer.tabs.close")});
    entries.push_back({.id = kOthers, .label = i18n::tr("viewer.tabs.close-others"), .enabled = m_docs.size() > 1});
    m_window.openContextMenu(std::move(entries), sceneX, sceneY, [this, id](std::int32_t item) {
      if (!m_docs.contains(id)) {
        return;
      }
      if (item == kClose) {
        closeRows({id});
      } else if (item == kOthers) {
        auto others = m_set.tabs();
        std::erase(others, id);
        closeRows(std::move(others));
      } else if (item == kSplit && canJoin(id)) {
        join(id, std::nullopt);
      } else if (item == kCompare && m_set.focused()) {
        compareByTime(id, *m_set.focused());
      } else if (item == kCompareWith) {
        compareWith();
      } else if (item == kLeave) {
        leave(id);
      }
    });
  }

  SplitView::Callbacks ViewerTabs::splitCallbacks() {
    return {
        .splitOf = [this](std::uint64_t id) { return m_set.splitOf(id); },
        .content = [this](Renderer& renderer, std::uint64_t id, float width,
                          float height) { return m_docs.at(id)->build(renderer, width, height); },
        .caption = [](std::uint64_t) { return SplitView::Caption{}; },
        .surface = [](std::uint64_t) { return colorSpecFromRole(ColorRole::SolidRegular); },
        .focus = [this](std::uint64_t id) { select(id); },
        .minimum =
            [this] {
              const float s = m_window.uiScale();
              return std::pair{Tokens::componentViewerSplitMinWidth * s, Tokens::componentViewerSplitMinHeight * s};
            },
        // A pane's fit width follows its new size once the size is at rest; the layout after a resize settles it.
        .settle =
            [this](std::uint64_t id, float width, float height) {
              if (!m_window.contentSizeMoving()) {
                settlePane(id, width, height);
              }
            },
        .ring = [] { return true; },
        .fitAccessory = [this](Renderer& renderer, std::uint64_t id, Node& caption, float width) {
          if (m_docs.contains(id)) {
            m_docs.at(id)->fitCaption(renderer, caption, width);
          }
        },
        .placeAlone = [this](float shown) { return active() != nullptr && active()->showWidth(shown); },
        .centred = true,
    };
  }

  void ViewerTabs::updateTitle() {
    if (const ViewerWindow* tab = active()) {
      m_window.setTitle(tab->title());
    }
    for (UnsavedDot* dot : *m_unsavedDots) {
      dot->setVisible(m_docs.contains(dot->document) && m_docs.at(dot->document)->unsaved());
    }
    bool texts = false;
    for (const std::uint64_t id : m_set.visible()) {
      const ViewerWindow& doc = *m_docs.at(id);
      texts = m_split.setCaption(id, doc.title(), doc.unsaved() ? i18n::tr("viewer.tabs.edited") : "", colorSpecFromRole(ColorRole::Label2)) ||
              texts;
    }
    if (texts) {
      m_window.updateInPlace([this](Renderer& renderer) { m_split.fitCaptions(renderer); });
    }
  }

  void ViewerTabs::syncImmersive() {
    if (m_window.fullscreen() == m_immersive) {
      return;
    }
    m_immersive = m_window.fullscreen();
    // Not inside the build that noticed it: the sidebar spring drives the nodes that build makes.
    DeferredCall::callLater([this, immersive = m_immersive, alive = std::weak_ptr<bool>(m_alive)] {
      if (alive.expired()) {
        return;
      }
      if (immersive) {
        m_window.closeSidebarOverlay();
        m_sidebarBeforeImmersive = m_window.sidebarDocked();
        m_window.setSidebarDocked(false);
      } else {
        m_window.setSidebarDocked(m_sidebarBeforeImmersive);
      }
    });
  }

  std::unique_ptr<Node> ViewerTabs::build(Renderer& renderer, float width, float height) {
    m_closed.clear(); // the window dropped the old scene before this build
    registerDropTarget();
    syncImmersive();
    m_toast.detach();
    if (active() == nullptr) {
      m_slot = nullptr;
      m_split.reset();
      if (!m_blank) {
        m_blank = std::make_unique<ViewerWindow>(m_loop, m_window, m_state, m_budget, m_text, m_files);
      }
      if (!m_keepReading) {
        m_keepReading = std::make_unique<KeepReading>(m_window, m_state, [this](const std::filesystem::path& path) {
          if (openDropped) {
            openDropped({path});
          }
        });
      }
      auto covers = m_keepReading->build(width, height);
      return covers ? std::move(covers) : m_blank->build(renderer, width, height);
    }
    if (m_keepReading) {
      m_keepReading->detach();
    }
    auto slot = ui::column({.align = FlexAlign::Stretch, .width = width, .height = height});
    m_slot = slot.get();
    fillSlot(renderer, width, height);
    m_toast.attach(*slot, renderer, m_window.uiScale(), width, height);
    return slot;
  }

  void ViewerTabs::showToast(std::string text, std::string actionLabel, std::function<void()> action) {
    if (text.empty()) { // what it offered is out of date
      m_toast.hide();
      return;
    }
    ViewerWindow* tab = active();
    // About a document that only just opens: its text is worth more now than the bar over it.
    const bool opens = tab != nullptr && tab->loading();
    if (opens) {
      tab->coverBars(true);
    }
    m_toast.setBottom(tab != nullptr ? tab->barSpace() : 0.0F);
    m_toast.setInstead(opens ? tab->barBottom() : 0.0F);
    m_toast.show(std::move(text), std::move(actionLabel), std::move(action));
    m_toastTimer.start(kToastTime, [this] {
      m_toast.hide();
      for (const auto& [id, one] : m_docs) {
        one->coverBars(false);
      }
    });
    syncToast();
  }

  // Out of the current event: the button of the message it replaces may be what runs.
  void ViewerTabs::syncToast() {
    DeferredCall::callLaterIfAlive(m_alive, [this] {
      m_window.updateInPlace([this](Renderer& renderer) {
        const std::unique_ptr<Node> old = m_toast.sync(renderer);
        m_window.input().forgetDetached(); // while the old capsule still lives
      });
    });
  }

  // Concept C (.agent/DESIGN-viewer.md "Chrome v2"): search, Documents, then the switch and its list. The order is fixed:
  // nothing above the switch moves when a search opens.
  std::unique_ptr<Node> ViewerTabs::buildSidebar(Renderer& renderer, float width) {
    const float s = m_window.uiScale();
    const float pad = Tokens::spaceP8 * s;
    auto side = ui::column({.align = FlexAlign::Stretch, .gap = pad, .padding = pad, .width = width});
    ViewerWindow* tab = active();
    m_manyRow = nullptr;
    m_window.refreshSidebarStrip(); // another document has other sections
    if (tab == nullptr) {
      return side;
    }
    if (auto search = tab->buildSearch()) {
      side->addChild(std::move(search));
    }
    if (m_set.tabs().size() >= 2 || !tab->isPdf()) {
      side->addChild(buildDocuments(width - 2.0F * pad));
    }
    if (auto list = tab->buildSidebarList(renderer, width - 2.0F * pad)) {
      side->addChild(std::move(list));
    }
    return side;
  }

  // One 32 row per document; past 4, the first 3 and a "N more" row that steps to the next one.
  std::unique_ptr<Node> ViewerTabs::buildDocuments(float width) {
    const float s = m_window.uiScale();
    constexpr std::size_t kShown = 3;
    const auto& tabs = m_set.tabs();
    const bool cut = tabs.size() > kShown + 1 && !m_allDocuments;
    auto group = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * s});
    auto head = ui::row({.align = FlexAlign::Center});
    head->setPadding(0.0F, Tokens::spaceP8 * s);
    const ColorSpec footnote = colorSpecFromRole(ColorRole::Label2);
    head->addChild(ui::label({.text = i18n::tr("viewer.tabs.documents"), .fontSize = Tokens::typeFootnote.size * s,
                              .fontWeight = FontWeight::SemiBold, .color = footnote, .maxLines = 1, .flexGrow = 1.0F}));
    head->addChild(ui::label({.text = std::to_string(tabs.size()), .fontSize = Tokens::typeFootnote.size * s,
                              .fontWeight = FontWeight::Medium, .color = footnote}));
    group->addChild(std::move(head));
    const auto later = [this](auto fn) {
      DeferredCall::callLater([this, fn, alive = std::weak_ptr<bool>(m_alive)] {
        if (!alive.expired()) {
          fn(*this);
        }
      });
    };
    m_rowStart = m_set.rowStart(m_rowStart, kShown);
    const auto first = cut ? tabs.begin() + static_cast<std::ptrdiff_t>(m_rowStart) : tabs.begin();
    const std::vector<std::uint64_t> rows(first, cut ? first + kShown : tabs.end());
    m_rowWidth = width;
    const auto row = [&](std::string glyph, std::string text, bool on, ColorRole ink, std::function<void(ViewerTabs&)> run,
                         std::string name, std::optional<std::uint64_t> doc = std::nullopt) {
      auto r = documentRow(std::move(glyph), std::move(text), on, ink,
                           on ? selectionTint() : clearColorSpec(), width, s);
      auto area = ui::inputArea({.cursorShape = ::CursorShape::Pointer, .participatesInLayout = false});
      area->setSize(width, Tokens::componentSidebarRow * s);
      // A document row drags onto a pane half to join the split; a right click opens its menu.
      enum class Drag : std::uint8_t { Idle, Pressed, Dragging, Dropped };
      struct RowDrag {
        Drag phase = Drag::Idle;
        float x = 0.0F;
        float y = 0.0F;
      };
      auto drag = std::make_shared<RowDrag>();
      if (doc) {
        area->setAcceptedButtons(InputArea::buttonMask({BTN_LEFT, BTN_MIDDLE, BTN_RIGHT}));
        area->setOnPress([this, drag, node = r.get(), id = *doc](const InputArea::PointerData& d) {
          if (d.button != BTN_LEFT) {
            return;
          }
          if (d.pressed) {
            *drag = {.phase = Drag::Pressed, .x = d.sceneX, .y = d.sceneY};
            // A drag whose row went away mid-drag never dropped: its ghost goes now.
            if (std::exchange(m_dragGhost, false)) {
              m_window.clearDragGhost();
              m_split.showDropPreview({});
            }
            return;
          }
          const bool dropped = drag->phase == Drag::Dragging;
          drag->phase = dropped ? Drag::Dropped : Drag::Idle;
          if (dropped) {
            node->setOpacity(1.0F);
            rowDrag(id, true, d.sceneX, d.sceneY);
          }
        });
        area->setOnMotion([this, drag, node = r.get(), id = *doc, s](const InputArea::PointerData& d) {
          if (drag->phase == Drag::Pressed && std::hypot(d.sceneX - drag->x, d.sceneY - drag->y) > Tokens::spaceP4 * s) {
            drag->phase = Drag::Dragging;
            node->setOpacity(Tokens::componentSplitDragSourceOpacity);
          }
          if (drag->phase == Drag::Dragging) {
            rowDrag(id, false, d.sceneX, d.sceneY);
          }
        });
      }
      area->setOnClick([this, later, run, drag, doc](const InputArea::PointerData& d) {
        if (d.button == BTN_RIGHT && doc) {
          openRowMenu(*doc, d.sceneX, d.sceneY);
        } else if (d.button == BTN_MIDDLE && doc) {
          later([id = *doc](ViewerTabs& tabs) { tabs.closeRows({id}); });
        } else if (d.button == BTN_LEFT && std::exchange(drag->phase, Drag::Idle) != Drag::Dropped) {
          later(run);
        }
      });
      Accessible& a = area->accessibleState();
      a.role = AccessibleRole::Tab;
      a.name = std::move(name);
      a.selected = on;
      auto* hover = area.get();
      r->addChild(std::move(area));
      if (doc) {
        auto dot = std::make_unique<UnsavedDot>(m_unsavedDots, *doc);
        const float size = Tokens::spaceP8 * s;
        dot->setFill(colorSpecFromRole(ColorRole::Accent));
        dot->setRadius(size / 2.0F);
        dot->setSize(size, size);
        dot->setHitTestVisible(false);
        dot->setVisible(m_docs.at(*doc)->unsaved());
        r->addChild(std::move(dot));
        Button* close = nullptr;
        const float side = (Tokens::componentSidebarRow - Tokens::spaceP8) * s;
        r->addChild(ui::button({.out = &close, .glyph = std::string("x"), .glyphSize = Tokens::sizeSymbolInline * s,
                                .variant = ButtonVariant::Ghost, .tooltip = i18n::tr("viewer.tabs.close"),
                                .width = side, .height = side,
                                .onClick = [later, id = *doc] {
                                  later([id](ViewerTabs& tabs) { tabs.closeRows({id}); });
                                }}));
        if (!on) {
          // Reserve its width: entering a row must not change the title's ellipsis.
          close->setOpacity(0.0F);
          hover->setOnEnter([close](const InputArea::PointerData&) { close->setOpacity(1.0F); });
          hover->setOnLeave([close] { close->setOpacity(0.0F); });
          close->setOnEnter([close] { close->setOpacity(1.0F); });
          close->setOnLeave([close] { close->setOpacity(0.0F); });
        }
      }
      group->addChild(std::move(r));
    };
    for (const std::uint64_t id : rows) {
      const std::string title = m_docs.at(id)->title();
      row("file", title, id == m_set.focused(), ColorRole::Label1, [id](ViewerTabs& t) {
        t.clickRow(id);
        t.m_window.sidebarChosen();
      }, title, id);
    }
    if (tabs.size() > kShown + 1) {
      const std::string text = cut ? i18n::tr("viewer.tabs.more", "count", tabs.size() - rows.size()) : i18n::tr("viewer.tabs.show-fewer");
      row("dots", text, false, ColorRole::Label2, [](ViewerTabs& t) {
        t.m_allDocuments = !t.m_allDocuments;
        t.m_window.rebuildSidebar();
      }, text);
    }
    if (const auto pdfs = std::ranges::count_if(tabs, [this](std::uint64_t id) { return m_docs.at(id)->holdsPdf(); }); pdfs > 1) {
      const std::string text = i18n::tr("viewer.many.row", "count", pdfs);
      row("wand", text, false, ColorRole::Label2, [](ViewerTabs& t) { t.changeAll(); }, text);
      m_manyRow = group->children().back().get();
    }
    return group;
  }

} // namespace viewer
