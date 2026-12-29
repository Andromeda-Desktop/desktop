#include "pages_view.h"

#include "new_scans.h"
#include "office_file.h"

#include "app/app_loop.h"
#include "app/app_window.h"
#include "app/file_chooser.h"
#include "core/deferred_call.h"
#include "core/blocking_pool.h"
#include "core/files/directory_scanner.h"
#include "core/input/key_modifiers.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "new_file.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/context_menu.h"
#include "ui/controls/flex.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "tokens/sidebar.h"

#include <algorithm>
#include <numeric>
#include <array>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <format>
#include <sys/mman.h>
#include <unistd.h>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace viewer {

  namespace {
    constexpr Logger kLog("viewer");
    constexpr std::array kCells{88.0F, 112.0F, 144.0F, 192.0F, 256.0F, 344.0F};
    constexpr float kRail = 120.0F;      // the sidebar of a narrow window has less
    constexpr float kOtherCell = 104.0F; // as the pages in the sidebar of the other words
    constexpr std::chrono::milliseconds kFrame{50};
    constexpr std::chrono::seconds kPatience{60}; // a long document takes its time to give pages

    std::vector<std::uint8_t> bytesOf(const Order& pages) {
      std::vector<std::uint8_t> out(pages.size() * sizeof(std::uint32_t));
      std::memcpy(out.data(), pages.data(), out.size());
      return out;
    }

    std::vector<std::uint8_t> bytesOf(const std::vector<std::size_t>& pages) { return bytesOf(Order(pages.begin(), pages.end())); }

    int memfdOf(const std::vector<std::uint8_t>& bytes) {
      const int fd = memfd_create("viewer-pages", MFD_CLOEXEC);
      if (fd >= 0 && (write(fd, bytes.data(), bytes.size()) != static_cast<ssize_t>(bytes.size()) || lseek(fd, 0, SEEK_SET) != 0)) {
        close(fd);
        return -1;
      }
      return fd;
    }

    std::string countOf(const char* one, const char* many, std::size_t count) {
      return count == 1 ? i18n::tr(one) : i18n::tr(many, "count", count);
    }
  } // namespace

  PagesView::PagesView(Host host)
      : m_host(std::move(host)),
        m_grid({.loop = m_host.loop, .window = m_host.window, .size = m_host.size, .chosen = [this] { m_host.bars(); },
                .open = [this](std::size_t page) { m_host.read(page); }, .menu = [this](float x, float y) { menu(x, y); },
                .drag = [this](PageGrid::Drag phase, float x, float y) { drag(phase, x, y, true); }}),
        m_other({.loop = m_host.loop, .window = m_host.window,
                 .size = [this](std::size_t page) { return page < m_source.sizes.size() ? m_source.sizes[page] : PageSize{612.0F, 792.0F}; },
                 .chosen =
                     [this] {
                       if (m_addButton != nullptr) {
                         const std::size_t some = m_other.chosenCount();
                         m_addButton->setText(some == 0 ? i18n::tr("viewer.pages.add-all", "count", m_other.count())
                                                        : countOf("viewer.pages.add-one", "viewer.pages.add-some", some));
                       }
                     },
                 // As a double click opens things elsewhere, here it brings the page over.
                 .open = [this](std::size_t) { addFromSource(afterChosen()); }, .menu = nullptr,
                 .drag = [this](PageGrid::Drag phase, float x, float y) { drag(phase, x, y, false); }}),
        m_extras({.loop = m_host.loop, .window = m_host.window, .helper = m_host.helper, .size = m_host.size, .count = [this] { return m_grid.count(); },
                  .chosen = [this] { return m_grid.chosen(); }, .name = [this] { return m_host.path.stem().string(); },
                  .change = [this](preview::HelperMsg msg, std::vector<std::uint8_t> body) { m_host.change(msg, std::move(body), nullptr, {}, {}); }}),
        m_split({.window = m_host.window, .helper = m_host.helper, .count = [this] { return m_grid.count(); }, .chosen = [this] { return m_grid.chosen(); },
                 .chapters = m_host.chapters, .chooser = m_host.chooser, .toast = m_host.toast, .path = m_host.path}) {
    m_other.setCell(kOtherCell);
  }

  PagesView::~PagesView() { closeSource(); }

  void PagesView::start(std::size_t count, std::size_t page) {
    m_grid.start(m_host.helper(), count);
    m_grid.setCurrent(page);
    m_grid.reveal(page);
  }

  std::unique_ptr<Node> PagesView::build(Renderer& renderer, float width, float height, float below) {
    const float s = m_host.window->uiScale();
    const float high = Tokens::sizeControlM * s;
    const float top = Tokens::spaceP8 * s;
    auto root = ui::column({.align = FlexAlign::Stretch, .width = width, .height = height});
    std::unique_ptr<Flex> row;
    // With glyph and name, then the names alone, then the glyphs alone.
    for (int fit = 0; fit < 3; ++fit) {
      row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .paddingV = top, .paddingH = top});
      const auto add = [&](const char* glyph, const char* key, std::function<void(const Button*)> run) {
        Button* made = nullptr;
        auto button = ui::button({.out = &made, .text = fit < 2 ? std::optional(i18n::tr(key)) : std::nullopt,
                                  .glyph = fit == 1 ? std::nullopt : std::optional(std::string(glyph)),
                                  .glyphSize = (fit < 2 ? Tokens::sizeSymbolInline : Tokens::sizeSymbol) * s, .variant = ButtonVariant::Tonal,
                                  .tooltip = fit < 2 ? std::nullopt : std::optional(i18n::tr(key)), .radius = high / 2.0F,
                                  .width = fit < 2 ? std::nullopt : std::optional(high), .height = high});
        made->setOnClick([made, run = std::move(run)] { run(made); });
        row->addChild(std::move(button));
        return made;
      };
      if (m_scans) {
        add("wand", "viewer.scans.clean", [this](const Button*) { clean(); });
      }
      m_numbersButton = add("hash", "viewer.pages.numbers", [this](const Button* b) { m_extras.open(PageExtras::What::Numbers, b); });
      m_watermarkButton = add("rubber-stamp", "viewer.pages.watermark", [this](const Button* b) { m_extras.open(PageExtras::What::Watermark, b); });
      add("crop", "viewer.pages.crop", [this](const Button* b) { m_extras.open(PageExtras::What::Crop, b); });
      m_sizeButton = add("dimensions", "viewer.pages.size", [this](const Button* b) { m_extras.open(PageExtras::What::Size, b); });
      add("file-plus", "viewer.pages.blank", [this](const Button*) { blank(); });
      m_splitButton = add("arrows-split-2", "viewer.pages.split", [this](const Button* b) { m_split.open(b); });
      row->layout(renderer);
      if (row->width() <= width) {
        break;
      }
    }
    row->setJustify(FlexJustify::Center);
    row->setMinWidth(width);
    root->addChild(std::move(row));
    auto grid = m_grid.build(width, height - high - 2.0F * top, below);
    grid->setFlexGrow(1.0F);
    root->addChild(std::move(grid));
    return root;
  }

  void PagesView::forget() {
    m_grid.forget();
    m_splitButton = m_numbersButton = m_watermarkButton = m_sizeButton = nullptr;
  }

  void PagesView::split() {
    // The view may have been asked for just now: its button is there after the next frame.
    m_openTimer.start(kFrame, [this] {
      if (m_splitButton != nullptr) {
        m_split.open(m_splitButton);
      }
    });
  }

  void PagesView::numbers() {
    m_openTimer.start(kFrame, [this] {
      if (m_numbersButton != nullptr) {
        m_extras.open(PageExtras::What::Numbers, m_numbersButton);
      }
    });
  }

  void PagesView::watermark() {
    m_openTimer.start(kFrame, [this] {
      if (m_watermarkButton != nullptr) {
        m_extras.open(PageExtras::What::Watermark, m_watermarkButton);
      }
    });
  }

  void PagesView::sizes() {
    m_openTimer.start(kFrame, [this] {
      if (m_sizeButton != nullptr) {
        m_extras.open(PageExtras::What::Size, m_sizeButton);
      }
    });
  }

  void PagesView::clean() {
    if (!m_host.cleaning().empty()) {
      return;
    }
    std::vector<std::size_t> pages = m_grid.chosen();
    if (pages.empty()) {
      pages.resize(m_grid.count());
      std::iota(pages.begin(), pages.end(), std::size_t{0});
    }
    m_host.clean(std::move(pages));
  }

  void PagesView::forgetSidebar() {
    m_other.forget();
    m_addButton = m_sourceButton = nullptr;
    m_password = nullptr;
  }

  // The bar under the pages: how many are chosen and what can be done with them.
  void PagesView::addTools(Flex& bar, bool wide) {
    const float s = m_host.window->uiScale();
    const std::size_t chosen = m_grid.chosenCount();
    if (std::string cleaning = m_host.cleaning(); !cleaning.empty()) {
      bar.addChild(ui::row({.align = FlexAlign::Center, .paddingH = Tokens::spaceP8 * s},
                           ui::label({.text = std::move(cleaning), .fontSize = Style::fontSizeBody * s,
                                      .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1})));
      bar.addChild(ui::button({.text = i18n::tr("viewer.scans.stop"), .variant = ButtonVariant::Ghost, .radius = Tokens::sizeControlM * s / 2.0F,
                               .height = Tokens::sizeControlM * s, .onClick = [this] { m_host.clean({}); }}));
      return;
    }
    auto count = ui::row({.align = FlexAlign::Center, .paddingH = Tokens::spaceP8 * s},
                         ui::label({.text = chosen == 0 ? countOf("viewer.pages.count-one", "viewer.pages.count", m_grid.count())
                                                        : i18n::tr("viewer.pages.chosen", "count", chosen),
                                    .fontSize = Style::fontSizeBody * s, .fontWeight = chosen == 0 ? FontWeight::Normal : FontWeight::SemiBold,
                                    .color = colorSpecFromRole(chosen == 0 ? ColorRole::Label2 : ColorRole::Label1), .maxLines = 1}));
    bar.addChild(std::move(count));
    const auto tool = [&](const char* glyph, const char* name, void (PagesView::*run)()) {
      const float side = Tokens::sizeControlM * s;
      bar.addChild(ui::button({.text = wide ? std::optional(i18n::tr(name)) : std::nullopt, .glyph = std::string(glyph),
                               .glyphSize = Tokens::sizeSymbol * s, .enabled = chosen > 0, .variant = ButtonVariant::Ghost,
                               .tooltip = wide ? std::nullopt : std::optional(i18n::tr(name)), .radius = side / 2.0F,
                               .width = wide ? std::nullopt : std::optional(side), .height = side, .onClick = [this, run] { (this->*run)(); }}));
    };
    bar.addChild(ui::button({.text = wide ? std::optional(i18n::tr("viewer.pages.turn")) : std::nullopt, .glyph = std::string("rotate-clockwise-2"),
                             .glyphSize = Tokens::sizeSymbol * s, .enabled = chosen > 0, .variant = ButtonVariant::Ghost,
                             .tooltip = wide ? std::nullopt : std::optional(i18n::tr("viewer.pages.turn")),
                             .radius = Tokens::sizeControlM * s / 2.0F, .width = wide ? std::nullopt : std::optional(Tokens::sizeControlM * s),
                             .height = Tokens::sizeControlM * s, .onClick = [this] { turn(1); }}));
    tool("file-export", "viewer.pages.own-file", &PagesView::ownFile);
    tool("trash", "viewer.pages.take-out", &PagesView::takeOut);
  }

  void PagesView::addSizes(Flex& bar) {
    const float s = m_host.window->uiScale();
    const float side = Tokens::sizeControlM * s;
    for (const int step : {-1, 1}) {
      const bool end = m_grid.cell() == (step < 0 ? kCells.front() : kCells.back());
      bar.addChild(ui::button({.glyph = std::string(step < 0 ? "minus" : "plus"), .glyphSize = Tokens::sizeSymbolInline * s, .enabled = !end,
                               .variant = ButtonVariant::Ghost, .tooltip = i18n::tr(step < 0 ? "viewer.pages.smaller" : "viewer.pages.larger"),
                               .radius = side / 2.0F, .width = side, .height = side, .onClick = [this, step] { resize(step); }}));
    }
  }

  void PagesView::resize(int steps) {
    const auto now = std::ranges::find(kCells, m_grid.cell()) - kCells.begin();
    const auto next = std::clamp<std::ptrdiff_t>(now + steps, 0, static_cast<std::ptrdiff_t>(kCells.size()) - 1);
    m_grid.setCell(kCells[static_cast<std::size_t>(next)]);
    m_host.bars();
  }

  bool PagesView::onKey(const KeyboardEvent& event) {
    const std::uint32_t mods = event.modifiers & (KeyMod::Ctrl | KeyMod::Alt | KeyMod::Shift);
    if ((event.sym == XKB_KEY_Delete || event.sym == XKB_KEY_BackSpace) && mods == 0U) {
      takeOut();
      return true;
    }
    if (event.sym == XKB_KEY_Escape && m_other.cancelDrag()) {
      return true;
    }
    // Alt and an arrow carry the chosen pages along.
    if (mods == KeyMod::Alt && (event.sym == XKB_KEY_Left || event.sym == XKB_KEY_Right)) {
      const std::vector<std::size_t> chosen = m_grid.chosen();
      if (chosen.empty()) {
        return false;
      }
      const std::size_t gap = event.sym == XKB_KEY_Left ? chosen.front() - (chosen.front() > 0 ? 1 : 0) : std::min(chosen.back() + 2, m_grid.count());
      arrange(movedTo(m_grid.count(), chosen, gap));
      return true;
    }
    return m_grid.onKey(event);
  }

  void PagesView::moved(const std::vector<std::uint32_t>& was, const std::vector<std::size_t>& redraw,
                        const std::vector<std::size_t>& resized) {
    m_grid.moved(was, redraw, resized);
    if (m_offered > 0 && --m_offered == 0) {
      m_host.toast({}, {}, {});
    }
    if (!was.empty()) {
      if (m_coming && m_coming->all == was.size()) {
        const Coming now = *std::exchange(m_coming, std::nullopt);
        std::vector<std::size_t> pages(now.count);
        std::ranges::generate(pages, [page = now.first]() mutable { return page++; });
        m_grid.choose(pages);
        m_grid.reveal(now.first);
      }
    }
    m_host.bars();
  }

  void PagesView::arrange(const Order& order, std::optional<Coming> choose) {
    if (order.size() == m_grid.count() && std::ranges::is_sorted(order)) {
      return; // as they are
    }
    m_coming = choose;
    m_host.change({.op = preview::op::PagesArrange}, bytesOf(order), nullptr, {}, {});
  }

  std::size_t PagesView::afterChosen() const {
    const std::vector<std::size_t> chosen = m_grid.chosen();
    return chosen.empty() ? m_grid.count() : chosen.back() + 1;
  }

  void PagesView::turn(int quarters) {
    if (const std::vector<std::size_t> chosen = m_grid.chosen(); !chosen.empty()) {
      m_host.change({.op = preview::op::PagesTurn, .a = static_cast<std::uint32_t>((quarters % 4 + 4) % 4)}, bytesOf(chosen), nullptr, {}, {});
    }
  }

  void PagesView::takeOut() {
    const std::vector<std::size_t> chosen = m_grid.chosen();
    if (chosen.empty()) {
      return;
    }
    if (chosen.size() == m_grid.count()) {
      m_host.toast(i18n::tr("viewer.pages.keep-one"), {}, {});
      return;
    }
    arrange(without(m_grid.count(), chosen));
    // What went is one press away.
    m_host.toast(countOf("viewer.pages.taken-one", "viewer.pages.taken", chosen.size()), i18n::tr("viewer.commands.undo"), [this] {
      m_host.change({.op = preview::op::Undo}, {}, nullptr, {}, {});
    });
    m_offered = 2; // the removal itself and what comes after it
  }

  void PagesView::twice() {
    const std::vector<std::size_t> chosen = m_grid.chosen();
    if (!chosen.empty()) {
      arrange(doubled(m_grid.count(), chosen), Coming{.first = chosen.back() + 1, .count = chosen.size(), .all = m_grid.count() + chosen.size()});
    }
  }

  void PagesView::blank() {
    const std::size_t at = afterChosen();
    m_coming = Coming{.first = at, .count = 1, .all = m_grid.count() + 1};
    m_host.change({.op = preview::op::PagesBlank, .a = static_cast<std::uint32_t>(at)}, {}, nullptr, {}, {});
  }

  void PagesView::ownFile() {
    const std::vector<std::size_t> chosen = m_grid.chosen();
    if (chosen.empty() || m_host.chooser() == nullptr) {
      return;
    }
    // "Trail guide, page 5" or "Trail guide, pages 5 to 7"; pages from here and there only by how many.
    const std::string stem = m_host.path.stem().string();
    const bool joined = chosen.back() - chosen.front() + 1 == chosen.size();
    const std::string name = chosen.size() == 1 ? i18n::tr("viewer.pages.file-one", "name", stem, "page", chosen.front() + 1)
        : joined ? i18n::tr("viewer.pages.file-range", "name", stem, "from", chosen.front() + 1, "to", chosen.back() + 1)
                 : i18n::tr("viewer.pages.file-some", "name", stem, "count", chosen.size());
    m_host.window->exportHandle([this, chosen, name, alive = std::weak_ptr<bool>(m_alive)](const std::string& parent) {
      if (alive.expired()) {
        return;
      }
      m_host.chooser()->saveFile(parent, i18n::tr("viewer.pages.own-file"), name + ".pdf",
                                 [this, chosen, alive](std::optional<std::filesystem::path> path) {
        if (alive.expired() || !path || m_host.helper() == nullptr) {
          return;
        }
        if (path->extension().empty()) {
          *path += ".pdf";
        }
        const auto failed = [this] { m_host.toast(i18n::tr("viewer.copy.not-saved"), {}, {}); };
        const auto file = NewFile::at(*path);
        const int list = file ? memfdOf(bytesOf(chosen)) : -1;
        if (list < 0) {
          kLog.warn("cannot write pages: {}", std::strerror(errno));
          failed();
          return;
        }
        m_host.helper()->request({.op = preview::op::PagesPick}, list, [](const preview::HelperReply&) {});
        close(list);
        m_host.helper()->request({.op = preview::op::PagesOut}, file->fd(), [this, file, failed, path = *path, alive](const preview::HelperReply& reply) {
          NewFile::finish(file, reply.msg.op == preview::op::Saved, [this, failed, path, alive](bool ok) {
            if (alive.expired()) {
              return;
            }
            if (!ok) {
              failed();
              return;
            }
            m_host.toast(i18n::tr("viewer.copy.saved", "name", path.filename().string()), i18n::tr("viewer.copy.show"),
                         [path] { showInFiles(path); });
          });
        });
      });
    });
  }

  void PagesView::menu(float x, float y) {
    enum : std::int32_t { kRead = 1, kRight, kLeft, kTwice, kBlank, kOwn, kOut };
    const bool one = m_grid.chosenCount() == 1;
    std::vector<ContextMenuControlEntry> entries;
    if (one) {
      entries.push_back({.id = kRead, .label = i18n::tr("viewer.pages.read")});
      entries.push_back({.separator = true});
    }
    entries.push_back({.id = kRight, .label = i18n::tr("viewer.pages.turn-right")});
    entries.push_back({.id = kLeft, .label = i18n::tr("viewer.pages.turn-left")});
    entries.push_back({.id = kTwice, .label = i18n::tr("viewer.pages.twice")});
    entries.push_back({.id = kBlank, .label = i18n::tr("viewer.pages.blank-after")});
    entries.push_back({.id = kOwn, .label = i18n::tr("viewer.pages.save-own")});
    entries.push_back({.separator = true});
    entries.push_back({.id = kOut, .label = i18n::tr("viewer.pages.take-out"), .enabled = m_grid.chosenCount() < m_grid.count()});
    m_host.window->openContextMenu(std::move(entries), x, y, [this, alive = std::weak_ptr<bool>(m_alive)](std::int32_t id) {
      if (alive.expired()) {
        return;
      }
      switch (id) {
      case kRead: m_host.read(m_grid.current()); break;
      case kRight: turn(1); break;
      case kLeft: turn(-1); break;
      case kTwice: twice(); break;
      case kBlank: blank(); break;
      case kOwn: ownFile(); break;
      case kOut: takeOut(); break;
      default: break;
      }
    });
  }

  void PagesView::drag(PageGrid::Drag phase, float x, float y, bool ours) {
    PageGrid& from = ours ? m_grid : m_other;
    const float s = m_host.window->uiScale();
    if (phase == PageGrid::Drag::Begin) {
      std::unique_ptr<Node> ghost;
      m_host.window->updateInPlace([&](Renderer& renderer) { ghost = from.ghost(renderer); });
      if (ghost) {
        m_host.window->setDragGhost(std::move(ghost));
      }
      from.fade(true);
    }
    if (phase == PageGrid::Drag::Begin || phase == PageGrid::Drag::Move) {
      m_host.window->moveDragGhost(x + Tokens::spaceP8 * s, y + Tokens::spaceP8 * s);
      (void)m_grid.aim(x, y);
      return;
    }
    const auto gap = phase == PageGrid::Drag::Drop ? m_grid.aim(x, y) : std::nullopt;
    m_grid.endAim();
    from.fade(false);
    m_host.window->clearDragGhost();
    if (!gap) {
      return;
    }
    if (ours) {
      arrange(movedTo(m_grid.count(), m_grid.chosen(), *gap));
    } else {
      addFromSource(*gap);
    }
  }

  void PagesView::put(std::shared_ptr<preview::SharedFd> pdf, std::size_t gap, std::function<void()> refused) {
    m_host.change({.op = preview::op::PagesIn, .a = static_cast<std::uint32_t>(gap)}, {}, std::move(pdf),
                  [this, gap, before = m_grid.count()](std::uint32_t count) { m_coming = Coming{.first = gap, .count = count, .all = before + count}; }, std::move(refused));
  }

  bool PagesView::aimFiles(float sceneX, float sceneY) { return m_grid.aim(sceneX, sceneY).has_value(); }

  bool PagesView::dropFiles(const std::vector<std::filesystem::path>& paths, float sceneX, float sceneY) {
    const auto gap = m_grid.aim(sceneX, sceneY);
    m_grid.endAim();
    if (!gap) {
      return false;
    }
    addFiles(paths, *gap);
    return true;
  }

  // All pages of each PDF, and a page for each picture.
  void PagesView::addFiles(const std::vector<std::filesystem::path>& paths, std::size_t gap) {
    m_filesAt = gap;
    m_filesIn = 0;
    m_filesBefore = m_grid.count();
    m_files.clear();
    for (const std::filesystem::path& path : paths) {
      std::error_code ec;
      if (std::filesystem::is_directory(path, ec)) {
        const auto pictures = NewScans::picturesIn(path);
        m_files.insert(m_files.end(), pictures.begin(), pictures.end());
      } else {
        m_files.push_back(path);
      }
    }
    std::ranges::reverse(m_files); // the next one is at the back
    putNext();
  }

  void PagesView::putNext() {
    if (m_files.empty()) {
      if (m_filesIn > 0) {
        m_coming = Coming{.first = m_filesAt, .count = m_filesIn, .all = m_filesBefore + m_filesIn};
      }
      return;
    }
    const std::filesystem::path path = m_files.back();
    m_files.pop_back();
    if (!preview::isOfficeFile(path)) {
      putFile(path);
      return;
    }
    // A Word or Excel file goes in as the PDF of it.
    const std::string name = path.filename().string();
    m_host.toast(i18n::tr("viewer.office.making", "name", name), {}, {});
    BlockingPool::instance().run<preview::OfficePdf>(m_alive, [path] { return preview::officePdf(path); }, [this, name](const preview::OfficePdf& made) {
      if (!made.path.empty()) {
        m_host.toast({}, {}, {});
        putFile(made.path);
        return;
      }
      m_host.toast(i18n::tr(made.missing ? "viewer.office.needs" : "viewer.pages.not-added", "name", name), {}, {});
      putNext();
    });
  }

  void PagesView::putFile(const std::filesystem::path& path) {
    const bool picture = DirectoryScanner::isImagePath(path);
    const auto done = [this](std::uint32_t count) {
      m_filesIn += count;
      putNext();
    };
    const auto refused = [this, path, picture] {
      // Locked, damaged or no PDF: the sidebar asks for the password or says which.
      if (!picture) {
        openSource(path.filename().string(), path, nullptr);
      }
      m_host.toast(i18n::tr("viewer.pages.not-added", "name", path.filename().string()), {}, {});
      putNext();
    };
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
      refused();
      return;
    }
    auto file = std::make_shared<preview::SharedFd>(fd);
    std::array<std::uint8_t, 3> start{};
    const bool jpeg = pread(fd, start.data(), start.size(), 0) == static_cast<ssize_t>(start.size()) && start == std::array<std::uint8_t, 3>{0xFF, 0xD8, 0xFF};
    if (picture && !jpeg) {
      putPicture(path, done, refused);
      return;
    }
    // A photo goes in as it is.
    m_host.change({.op = preview::op::PagesIn, .a = static_cast<std::uint32_t>(m_filesAt + m_filesIn)}, {}, std::move(file), done, refused);
  }

  void PagesView::putPicture(const std::filesystem::path& path, std::function<void(std::uint32_t)> done, std::function<void()> refused) {
    constexpr std::uint32_t kLargest = 5000; // px of a side: 600 dots per inch on A5, 420 on A4
    m_pictures.request(path.string(), kLargest, kLargest, [this, done = std::move(done), refused = std::move(refused)](const preview::Pixels& pixels) {
      const std::size_t row = static_cast<std::size_t>(pixels.width) * 4;
      if (pixels.width == 0 || pixels.height == 0 || pixels.stride < row || pixels.bytes.size() < static_cast<std::size_t>(pixels.stride) * (pixels.height - 1) + row) {
        refused();
        return;
      }
      std::vector<std::uint8_t> packed;
      packed.reserve(row * pixels.height);
      for (std::uint32_t y = 0; y < pixels.height; ++y) {
        const auto line = pixels.bytes.subspan(static_cast<std::size_t>(y) * pixels.stride, row);
        packed.insert(packed.end(), line.begin(), line.end());
      }
      m_host.change({.op = preview::op::PagesIn, .a = static_cast<std::uint32_t>(m_filesAt + m_filesIn), .b = pixels.width, .c = pixels.height},
                    std::move(packed), nullptr, done, refused);
    });
  }

  // The sidebar: another file and its pages.
  std::unique_ptr<Node> PagesView::buildSidebar(float width) {
    forgetSidebar();
    const float s = m_host.window->uiScale();
    auto side = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s, .width = width, .flexGrow = 1.0F});
    if (width < kRail * s) { // the window is narrow: the two buttons, without words
      const auto add = [&](Button** out, const char* glyph, std::string tip, std::function<void()> run) {
        side->addChild(ui::button({.out = out, .glyph = std::string(glyph), .glyphSize = Tokens::sizeSymbol * s, .variant = ButtonVariant::Tonal, .tooltip = std::move(tip),
                                   .radius = Style::scaledRadius(Tokens::componentSidebarRowRadius, s), .width = width, .height = Tokens::sizeControlL * s,
                                   .onClick = std::move(run)}));
      };
      const bool ready = m_source.state == Source::State::Ready;
      add(&m_sourceButton, "folder-open", ready ? m_source.name : i18n::tr("viewer.pages.add-from"), [this] { chooseSource(); });
      if (ready) {
        add(nullptr, "plus", i18n::tr("viewer.pages.add-all", "count", m_other.count()), [this] { addFromSource(afterChosen()); });
      }
      return side;
    }
    side->addChild(ui::row({.align = FlexAlign::Center, .paddingH = Tokens::spaceP8 * s},
                           ui::label({.text = i18n::tr("viewer.pages.add-from"), .fontSize = Tokens::typeFootnote.size * s,
                                      .fontWeight = FontWeight::SemiBold, .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1})));
    const bool none = m_source.state == Source::State::None;
    const float radius = Style::scaledRadius(Tokens::componentSidebarRowRadius, s);
    side->addChild(ui::button({.out = &m_sourceButton, .text = none ? i18n::tr("viewer.pages.choose-file") : m_source.name, .glyph = std::string("chevron-down"),
                               .glyphSize = Tokens::sizeSymbolInline * s, .variant = ButtonVariant::Tonal, .radius = radius, .width = width,
                               .height = Tokens::sizeControlL * s, .onClick = [this] { chooseSource(); },
                               .configure = [&](Button& b) { b.setGlyphTrailing(true); }}));
    const auto say = [&](const std::string& text) {
      side->addChild(ui::row({.paddingH = Tokens::spaceP8 * s},
                             ui::label({.text = text, .fontSize = Tokens::typeFootnote.size * s, .color = colorSpecFromRole(ColorRole::Label2),
                                        .maxWidth = width - 2.0F * Tokens::spaceP8 * s, .maxLines = 4})));
    };
    switch (m_source.state) {
    case Source::State::None:
      say(i18n::tr("viewer.pages.or-drop"));
      break;
    case Source::State::Loading:
      break;
    case Source::State::Failed:
      say(i18n::tr("viewer.pages.unreadable"));
      break;
    case Source::State::Locked:
      say(i18n::tr(m_wrong ? "viewer.locked.wrong" : "viewer.pages.locked"));
      side->addChild(ui::input({.out = &m_password, .placeholder = i18n::tr("viewer.locked.password"), .fontSize = Style::fontSizeBody * s,
                                .controlHeight = Tokens::sizeControlM * s, .passwordMode = true, .width = width,
                                .onSubmit = [this](const std::string& text) {
                                  if (!text.empty() && text.size() <= preview::kMaxPayload && text.find('\0') == std::string::npos) {
                                    askSource(text);
                                  }
                                }}));
      break;
    case Source::State::Ready: {
      const std::size_t some = m_other.chosenCount();
      side->addChild(ui::button({.out = &m_addButton,
                                 .text = some == 0 ? i18n::tr("viewer.pages.add-all", "count", m_other.count())
                                                   : countOf("viewer.pages.add-one", "viewer.pages.add-some", some),
                                 .variant = ButtonVariant::Tonal, .radius = radius, .width = width, .height = Tokens::sizeControlM * s,
                                 .onClick = [this] { addFromSource(afterChosen()); }}));
      auto pages = m_other.build(width, m_host.window->contentRect().height, 0.0F);
      pages->setSize(width, 0.0F);
      pages->setFlexGrow(1.0F);
      side->addChild(std::move(pages));
      break;
    }
    }
    return side;
  }

  void PagesView::chooseSource() {
    const std::vector<OpenPdf> others = m_host.others();
    if (others.empty() && m_source.state == Source::State::None) {
      pickSource();
      return;
    }
    std::vector<ContextMenuControlEntry> entries;
    for (std::size_t i = 0; i < others.size(); ++i) {
      entries.push_back({.id = static_cast<std::int32_t>(i + 2), .label = others[i].name, .radio = true, .toggleState = others[i].path == m_source.path ? 1 : 0});
    }
    if (!entries.empty()) {
      entries.push_back({.separator = true});
    }
    entries.push_back({.id = 0, .label = i18n::tr("viewer.pages.choose-other")});
    if (m_source.state != Source::State::None) {
      entries.push_back({.id = 1, .label = i18n::tr("viewer.pages.put-away")});
    }
    float x = 0.0F;
    float y = 0.0F;
    if (m_sourceButton != nullptr) {
      Node::mapToScene(m_sourceButton, 0.0F, m_sourceButton->height(), x, y);
    }
    m_host.window->openContextMenu(std::move(entries), x, y, [this, others, alive = std::weak_ptr<bool>(m_alive)](std::int32_t id) {
      if (alive.expired()) {
        return;
      }
      if (id == 0) {
        pickSource();
      } else if (id == 1) {
        closeSource();
        m_host.sidebar();
      } else if (const auto i = static_cast<std::size_t>(id - 2); i < others.size()) {
        const OpenPdf& pdf = others[i];
        pdf.copy([this, alive, name = pdf.name, path = pdf.path](std::shared_ptr<preview::SharedFd> copy) {
          if (!alive.expired()) {
            openSource(name, path, std::move(copy));
          }
        });
      }
    }, AppWindow::ContextMenuOrigin::PopupButton);
  }

  void PagesView::pickSource() {
    if (m_host.chooser() == nullptr) {
      return;
    }
    m_host.window->exportHandle([this, alive = std::weak_ptr<bool>(m_alive)](const std::string& parent) {
      if (alive.expired()) {
        return;
      }
      m_host.chooser()->openFiles(parent, i18n::tr("viewer.pages.add-from"), [this, alive](const std::vector<std::filesystem::path>& paths) {
        if (alive.expired() || paths.empty()) {
          return;
        }
        // One PDF shows its pages to pick from; several files, or pictures, go in whole.
        if (paths.size() == 1 && !DirectoryScanner::isImagePath(paths.front()) && !preview::isOfficeFile(paths.front())) {
          openSource(paths.front().filename().string(), paths.front(), nullptr);
        } else {
          addFiles(paths, afterChosen());
        }
      });
    });
  }

  void PagesView::closeSource() {
    m_other.start(nullptr, 0);
    if (m_source.helper) {
      m_host.loop->removeSource(m_source.helper.get());
    }
    m_source = {};
  }

  void PagesView::openSource(std::string name, std::filesystem::path path, std::shared_ptr<preview::SharedFd> copy) {
    closeSource();
    m_source.name = std::move(name);
    m_source.path = std::move(path);
    m_source.copy = std::move(copy);
    m_wrong = false;
    askSource({});
  }

  void PagesView::askSource(const std::string& password) {
    if (m_source.helper) {
      m_host.loop->removeSource(m_source.helper.get());
      // The reply that brought us here may still be on its stack.
      DeferredCall::callLater([old = std::shared_ptr<preview::HelperClient>(std::move(m_source.helper))] {});
    }
    m_source.state = Source::State::Loading;
    const std::string file = m_source.copy ? std::format("/proc/{}/fd/{}", getpid(), m_source.copy->get()) : m_source.path.string();
    m_source.helper = preview::HelperClient::start(preview::HelperKind::Pdf, file, kPatience);
    if (!m_source.helper) {
      m_source.state = Source::State::Failed;
      m_host.sidebar();
      return;
    }
    m_host.loop->addSource(m_source.helper.get());
    const std::vector<std::uint8_t> bytes(password.begin(), password.end());
    m_source.helper->request({.op = preview::op::Info}, bytes,
                             [this, helper = m_source.helper.get(), tried = !password.empty()](const preview::HelperReply& reply) {
      if (helper != m_source.helper.get()) {
        return;
      }
      if (reply.msg.op != preview::op::InfoReply || reply.msg.b == 0) {
        const bool locked = reply.msg.op == preview::op::Error && reply.msg.a == preview::kPasswordRequired;
        m_source.state = locked ? Source::State::Locked : Source::State::Failed;
        m_wrong = locked && tried;
        m_host.sidebar();
        return;
      }
      const std::size_t count = std::min<std::uint32_t>(reply.msg.b, 100000);
      m_source.sizes.assign(count, {static_cast<float>(reply.msg.c) / 100.0F, static_cast<float>(reply.msg.d) / 100.0F});
      askSizes(0, count);
    });
  }

  void PagesView::askSizes(std::size_t first, std::size_t count) {
    m_source.helper->request({.op = preview::op::Sizes, .a = static_cast<std::uint32_t>(first)},
                             [this, first, count, helper = m_source.helper.get()](const preview::HelperReply& reply) {
      if (helper != m_source.helper.get()) {
        return;
      }
      std::size_t next = count;
      if (reply.msg.op == preview::op::SizesReply && reply.data != nullptr) {
        const auto bytes = reply.data->bytes();
        const std::size_t got = std::min<std::size_t>({reply.msg.b, bytes.size() / sizeof(PageSize), count - first});
        static_assert(sizeof(PageSize) == 2 * sizeof(float));
        std::memcpy(m_source.sizes.data() + first, bytes.data(), got * sizeof(PageSize));
        next = got > 0 ? first + got : count;
      }
      if (next < count) {
        askSizes(next, count);
        return;
      }
      m_source.state = Source::State::Ready;
      m_other.start(helper, count);
      kLog.info("pages of another file: {}", count);
      m_host.sidebar();
    });
  }

  void PagesView::addFromSource(std::size_t gap) {
    if (m_source.state != Source::State::Ready || !m_source.helper) {
      return;
    }
    std::vector<std::size_t> pages = m_other.chosen();
    if (pages.empty()) {
      pages.resize(m_other.count());
      std::ranges::generate(pages, [page = std::size_t{0}]() mutable { return page++; });
    }
    const int list = memfdOf(bytesOf(pages));
    auto out = std::make_shared<preview::SharedFd>(memfd_create("viewer-part", MFD_CLOEXEC));
    const auto failed = [this] { m_host.toast(i18n::tr("viewer.pages.not-added", "name", m_source.name), {}, {}); };
    if (list < 0 || out->get() < 0) {
      if (list >= 0) {
        close(list);
      }
      failed();
      return;
    }
    m_source.helper->request({.op = preview::op::PagesPick}, list, [](const preview::HelperReply&) {});
    close(list);
    m_source.helper->request({.op = preview::op::PagesOut}, out->get(),
                             [this, out, gap, failed, helper = m_source.helper.get()](const preview::HelperReply& reply) {
      if (helper != m_source.helper.get()) {
        return;
      }
      if (reply.msg.op != preview::op::Saved) {
        failed();
        return;
      }
      m_other.choose({});
      put(out, std::min(gap, m_grid.count()), failed);
    });
  }

} // namespace viewer
