#include "page_split.h"

#include "app/app_popover.h"
#include "app/app_window.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "app/file_chooser.h"
#include "i18n/i18n.h"
#include "new_file.h"
#include "picture_node.h"
#include "render/scene/input_area.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"
#include "ui/controls/scroll_view.h"
#include "ui/controls/segmented.h"
#include "ui/controls/stepper.h"
#include "ui/files/file_format.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <format>
#include <sys/mman.h>
#include <sys/resource.h>
#include <system_error>
#include <unistd.h>

namespace viewer {

  namespace {
    constexpr Logger kLog("viewer");
    // The popover's measures, before the ui scale.
    constexpr float kWide = 400.0F;
    constexpr float kRow = 52.0F;
    constexpr float kRows = 4.6F; // in view: a part of one tells that there are more
    constexpr float kPageWide = 30.0F;
    constexpr float kPageHigh = 40.0F;
    constexpr std::size_t kListed = 200; // files with a row of their own
    constexpr std::size_t kLongest = 80; // letters of a chapter in a name
    const float& pad() { return Tokens::spaceP20; }
    const float& gap() { return Tokens::spaceP12; }
    const float& control() { return Tokens::sizeControlM; }

    std::unique_ptr<Label> words(std::string text, ColorRole role, float s, float size, FontWeight weight = FontWeight::Normal) {
      return ui::label({.text = std::move(text), .fontSize = size * s, .fontWeight = weight, .color = colorSpecFromRole(role), .maxLines = 1});
    }

    // A chapter's title as a file can be called.
    std::string asName(const std::string& title) {
      std::string out;
      std::size_t letters = 0;
      for (const char c : title) {
        const auto byte = static_cast<unsigned char>(c);
        if ((byte & 0xC0U) != 0x80U && letters++ == kLongest) {
          break;
        }
        out += byte < 0x20 || c == '/' || c == '\\' || c == ':' ? ' ' : c;
      }
      const auto from = out.find_first_not_of(" .");
      const auto to = out.find_last_not_of(" .");
      return from == std::string::npos ? std::string() : out.substr(from, to - from + 1);
    }

    std::string pagesText(PageRange pages) {
      return pages.second - pages.first == 1 ? i18n::tr("viewer.pages.split-page", "page", pages.first + 1)
                                             : i18n::tr("viewer.pages.split-pages", "from", pages.first + 1, "to", pages.second);
    }

    std::string nameOf(const std::string& stem, PageRange range) {
      return range.second - range.first == 1 ? i18n::tr("viewer.pages.file-one", "name", stem, "page", range.first + 1)
                                             : i18n::tr("viewer.pages.file-range", "name", stem, "from", range.first + 1, "to", range.second);
    }

    // Each file is open until it is written, and they are all asked for at once: so the pages are those of now.
    bool roomFor(std::size_t files) {
      rlimit limit{};
      const rlim_t wanted = files + 256;
      if (getrlimit(RLIMIT_NOFILE, &limit) != 0 || limit.rlim_cur >= wanted) {
        return true;
      }
      limit.rlim_cur = std::min(limit.rlim_max, wanted);
      return setrlimit(RLIMIT_NOFILE, &limit) == 0 && limit.rlim_cur >= wanted;
    }
  } // namespace

  PageSplit::PageSplit(Host host) : m_host(std::move(host)) {}

  void PageSplit::open(const Node* anchor) {
    const std::size_t count = m_host.count();
    if (count < 2) {
      m_host.toast(i18n::tr("viewer.pages.split-one"), {}, {});
      return;
    }
    m_ways = {Way::Each, Way::Some};
    const auto chapters = m_host.chapters();
    if (std::ranges::any_of(chapters, [&](const Chapter& c) { return c.page > 0 && c.page < count; })) {
      m_ways.push_back(Way::Chapters);
    }
    m_ways.push_back(Way::Size);
    if (const auto chosen = m_host.chosen(); std::ranges::any_of(chosen, [](std::size_t page) { return page > 0; }) && chosen.size() < count) {
      m_ways.push_back(Way::Chosen);
    }
    // Pages somebody chose, then the document's own parts: that is most often what is wanted.
    m_way = m_ways.back() == Way::Chosen ? Way::Chosen : m_ways[2] == Way::Chapters ? Way::Chapters : Way::Each;
    m_each = std::clamp(m_each, 2, static_cast<int>(std::min<std::size_t>(count, 9999)));
    m_folder = access(m_host.path.parent_path().c_str(), W_OK) == 0 ? m_host.path.parent_path() : std::filesystem::path();
    m_open = true;
    plan();
    const float height = 2.0F * pad() + Tokens::typeBody.line + 4.0F * gap() + 3.0F * control() + kRows * kRow;
    m_host.window->openPopover(anchor, 2.0F * pad() + kWide, height, [this](float s) { return build(s); }, AppPopover::Side::Below,
                               [this, alive = std::weak_ptr<bool>(m_alive)](bool shown) {
                                 if (!alive.expired() && !shown) {
                                   m_open = false;
                                   ++m_asked;
                                   m_shown.clear();
                                   m_pictures.clear();
                                 }
                               });
    askPictures();
  }

  void PageSplit::plan() {
    const std::size_t count = m_host.count();
    const std::string stem = m_host.path.stem().string();
    m_parts.clear();
    std::vector<PageRange> ranges;
    std::map<std::size_t, std::string> titles;
    switch (m_way) {
    case Way::Each: ranges = splitEvery(count, 1); break;
    case Way::Some: ranges = splitEvery(count, static_cast<std::size_t>(m_each)); break;
    case Way::Chosen: ranges = splitAt(count, m_host.chosen()); break;
    case Way::Size: askParts(); return;
    case Way::Chapters: {
      std::vector<std::size_t> starts;
      for (Chapter& chapter : m_host.chapters()) {
        starts.push_back(chapter.page);
        titles.emplace(chapter.page, asName(chapter.title));
      }
      ranges = splitAt(count, std::move(starts));
      break;
    }
    }
    const std::size_t digits = std::to_string(ranges.size()).size();
    for (const PageRange range : ranges) {
      std::string name;
      if (m_way == Way::Chapters) {
        const auto title = titles.find(range.first);
        name = std::format("{:0{}} {}", m_parts.size() + 1, digits, title != titles.end() && !title->second.empty() ? title->second : stem);
      } else {
        name = nameOf(stem, range);
      }
      m_parts.push_back({.pages = range, .name = std::move(name)});
    }
  }

  void PageSplit::askParts() {
    preview::HelperClient* helper = m_host.helper();
    if (helper == nullptr) {
      return;
    }
    m_cutting = true;
    helper->request({.op = preview::op::PagesParts, .b = static_cast<std::uint32_t>(m_most) * 1'000'000U},
                    [this, asked = ++m_cut, alive = std::weak_ptr<bool>(m_alive)](const preview::HelperReply& reply) {
                      if (alive.expired() || asked != m_cut || m_way != Way::Size) {
                        return;
                      }
                      m_cutting = false;
                      const auto bytes = reply.data != nullptr ? reply.data->bytes() : std::span<const std::uint8_t>{};
                      const std::string stem = m_host.path.stem().string();
                      const std::size_t count = m_host.count();
                      for (std::size_t i = 0; reply.msg.op == preview::op::PagesPartsReply && i < std::min<std::size_t>(reply.msg.a, bytes.size() / 12); ++i) {
                        std::uint32_t row[3];
                        std::memcpy(row, bytes.data() + i * sizeof(row), sizeof(row));
                        const PageRange pages{row[0], static_cast<std::size_t>(row[0]) + row[1]};
                        if (row[1] > 0 && pages.second <= count) {
                          m_parts.push_back({.pages = pages, .name = nameOf(stem, pages), .bytes = row[2]});
                        }
                      }
                      rebuild();
                    });
  }

  void PageSplit::rebuild() {
    DeferredCall::callLaterIfAlive(m_alive, [this] {
      if (m_open) {
        m_host.window->refreshPopover();
        askPictures();
      }
    });
  }

  void PageSplit::askPictures() {
    preview::HelperClient* helper = m_host.helper();
    if (helper == nullptr) {
      return;
    }
    const float px = m_host.window->uiScale() * m_host.window->pixelScale();
    for (std::size_t i = 0; i < std::min(m_parts.size(), kListed); ++i) {
      const std::size_t page = m_parts[i].pages.first;
      if (!m_pictures.try_emplace(page).second) {
        continue;
      }
      helper->request({.op = preview::op::Render, .a = static_cast<std::uint32_t>(page), .b = static_cast<std::uint32_t>(std::lround(kPageWide * px)), .c = 1024},
                      [this, page, asked = m_asked, alive = std::weak_ptr<bool>(m_alive)](const preview::HelperReply& reply) {
                        const auto& m = reply.msg;
                        // Untrusted sizes: rows must fit the stride and the mapping.
                        if (alive.expired() || asked != m_asked || m.op != preview::op::Page || reply.data == nullptr || m.b == 0 || m.b > 1024 || m.c > 1024 ||
                            m.b > m.d / 4 || static_cast<std::uint64_t>(m.d) * m.c > reply.data->bytes().size()) {
                          return;
                        }
                        Picture& picture = m_pictures[page];
                        picture.width = m.b;
                        picture.height = m.c;
                        for (std::uint32_t y = 0; y < m.c; ++y) {
                          const auto row = reply.data->bytes().subspan(static_cast<std::size_t>(y) * m.d, static_cast<std::size_t>(m.b) * 4);
                          picture.pixels.insert(picture.pixels.end(), row.begin(), row.end());
                        }
                        if (const auto node = m_shown.find(page); node != m_shown.end()) {
                          node->second->show(picture.pixels, picture.width, picture.height);
                          m_host.window->invalidatePopover();
                        }
                      });
    }
  }

  std::unique_ptr<Node> PageSplit::build(float s) {
    const float width = kWide * s;
    auto panel = ui::column({.align = FlexAlign::Start, .gap = gap() * s, .padding = pad() * s, .fillWidth = true, .fillHeight = true});
    panel->addChild(words(i18n::tr("viewer.pages.split-title"), ColorRole::Label1, s, Tokens::typeBody.size, FontWeight::SemiBold));
    std::vector<ui::SegmentedOption> options;
    for (const Way way : m_ways) {
      options.push_back({.label = i18n::tr(way == Way::Each       ? "viewer.pages.split-each"
                                           : way == Way::Some     ? "viewer.pages.split-some"
                                           : way == Way::Chapters ? "viewer.pages.split-chapters"
                                           : way == Way::Size     ? "viewer.pages.split-size"
                                                                  : "viewer.pages.split-chosen")});
    }
    panel->addChild(ui::segmented({.options = std::move(options), .selectedIndex = static_cast<std::size_t>(std::ranges::find(m_ways, m_way) - m_ways.begin()),
                                   .scale = s, .compact = true, .equalSegmentWidths = true, .width = width, .onChange = [this](std::size_t i) {
                                     m_way = m_ways[std::min(i, m_ways.size() - 1)];
                                     plan();
                                     rebuild();
                                   }}));
    // One line for every way, so that nothing moves when another is taken.
    auto how = ui::row({.align = FlexAlign::Center, .width = width, .height = control() * s});
    if (m_way == Way::Some) {
      how->addChild(words(i18n::tr("viewer.pages.split-count"), ColorRole::Label1, s, Tokens::typeBody.size));
      how->addChild(ui::row({.flexGrow = 1.0F}));
      how->addChild(ui::stepper({.minValue = 2, .maxValue = static_cast<int>(std::min<std::size_t>(m_host.count(), 9999)), .step = 1, .value = m_each,
                                 .scale = s, .onValueChanged = [this](int value) {
                                   if (value != m_each) {
                                     m_each = value;
                                     plan();
                                     rebuild();
                                   }
                                 }}));
    } else if (m_way == Way::Size) {
      how->addChild(words(i18n::tr("viewer.pages.split-most"), ColorRole::Label1, s, Tokens::typeBody.size));
      how->addChild(ui::row({.flexGrow = 1.0F}));
      how->addChild(ui::stepper({.minValue = 1, .maxValue = 999, .step = 1, .value = m_most, .scale = s, .valueSuffix = " MB", .onValueChanged = [this](int value) {
                                   if (value != m_most) {
                                     m_most = value;
                                     plan();
                                     rebuild();
                                   }
                                 }}));
    } else {
      how->addChild(words(i18n::tr(m_way == Way::Each       ? "viewer.pages.split-each-about"
                                   : m_way == Way::Chapters ? "viewer.pages.split-chapters-about"
                                                            : "viewer.pages.split-chosen-about"),
                          ColorRole::Label2, s, Tokens::typeFootnote.size));
    }
    panel->addChild(std::move(how));
    panel->addChild(buildList(s));
    auto end = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .width = width});
    const std::string place = m_folder.empty() ? i18n::tr("viewer.pages.split-where") : i18n::tr("viewer.pages.split-in", "folder", m_folder.filename().string());
    end->addChild(ui::button({.text = place, .glyph = std::string("folder"), .glyphSize = Tokens::sizeSymbolInline * s, .variant = ButtonVariant::Ghost,
                              .tooltip = m_folder.empty() ? std::nullopt : std::optional(i18n::tr("viewer.pages.split-in", "folder", m_folder.string())),
                              .maxWidth = width * 0.6F, .paddingH = Tokens::spaceP8 * s, .radius = Style::scaledRadius(Tokens::radiusR8, s),
                              .height = control() * s, .onClick = [this] { pickFolder(); }}));
    end->addChild(ui::row({.flexGrow = 1.0F}));
    Button* save = nullptr;
    end->addChild(ui::button({.out = &save, .text = m_parts.size() > 1 ? i18n::tr("viewer.pages.split-save", "count", m_parts.size()) : i18n::tr("viewer.pages.split"), .enabled = m_parts.size() > 1, .variant = ButtonVariant::Primary,
                              .radius = Style::scaledRadius(Tokens::radiusR8, s), .height = control() * s, .onClick = [this] { this->save(); }}));
    save->inputArea()->setTabFocusKey(AppPopover::kFocusKey); // Return saves
    panel->addChild(std::move(end));
    return panel;
  }

  std::unique_ptr<Node> PageSplit::buildList(float s) {
    m_shown.clear();
    const float width = kWide * s;
    auto scroll = ui::scrollView({.viewportPaddingH = 0.0F, .viewportPaddingV = 0.0F, .width = width, .height = kRows * kRow * s});
    Flex* list = scroll->content();
    list->setAlign(FlexAlign::Start);
    for (std::size_t i = 0; i < std::min(m_parts.size(), kListed); ++i) {
      const Part& part = m_parts[i];
      auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * s, .width = width, .height = kRow * s});
      const auto known = m_pictures.find(part.pages.first);
      float w = kPageWide * s;
      float h = kPageHigh * s;
      auto sheet = ui::node({.width = w, .height = h});
      auto view = std::make_unique<PictureNode>(w, h, ImageFit::Contain, 2.0F * s);
      if (known != m_pictures.end() && !known->second.pixels.empty()) {
        view->show(known->second.pixels, known->second.width, known->second.height);
      }
      m_shown[part.pages.first] = view.get();
      sheet->addChild(std::move(view));
      row->addChild(std::move(sheet));
      auto text = ui::column({.align = FlexAlign::Start, .gap = Tokens::spaceP2 * s, .width = width - (kPageWide + Tokens::spaceP12 + Tokens::spaceP12) * s});
      auto name = words(part.name, ColorRole::Label1, s, Tokens::typeBody.size);
      name->setMaxWidth(width - (kPageWide + 2.0F * Tokens::spaceP12) * s);
      text->addChild(std::move(name));
      if (m_way == Way::Chapters) { // the other names say it themselves
        text->addChild(words(pagesText(part.pages), ColorRole::Label2, s, Tokens::typeFootnote.size));
      } else if (m_way == Way::Size) {
        const bool large = part.bytes > static_cast<std::uint32_t>(m_most) * 1'000'000U; // one page, which cannot be cut
        const std::string size = formatFileSize(part.bytes);
        text->addChild(words(large ? i18n::tr("viewer.pages.split-large", "size", size) : size, large ? ColorRole::Warning : ColorRole::Label2, s,
                             Tokens::typeFootnote.size));
      }
      row->addChild(std::move(text));
      list->addChild(std::move(row));
    }
    if (m_way == Way::Size && m_parts.size() < 2) {
      auto row = ui::row({.align = FlexAlign::Center, .width = width, .height = kRow * s});
      row->addChild(words(i18n::tr(m_cutting || m_parts.empty() ? "viewer.pages.split-cutting" : "viewer.pages.split-small", "most", m_most), ColorRole::Label2, s,
                          Tokens::typeFootnote.size));
      list->addChild(std::move(row));
    }
    if (m_parts.size() > kListed) {
      auto row = ui::row({.align = FlexAlign::Center, .width = width, .height = kRow * s});
      row->addChild(words(i18n::tr("viewer.pages.split-more", "count", m_parts.size() - kListed), ColorRole::Label2, s, Tokens::typeFootnote.size));
      list->addChild(std::move(row));
    }
    return scroll;
  }

  void PageSplit::pickFolder() {
    if (m_host.chooser() == nullptr) {
      return;
    }
    m_host.window->exportHandle([this, alive = std::weak_ptr<bool>(m_alive)](const std::string& parent) {
      if (alive.expired()) {
        return;
      }
      m_host.chooser()->chooseFolder(parent, i18n::tr("viewer.pages.split-where"), [this, alive](std::optional<std::filesystem::path> path) {
        if (alive.expired() || !path) {
          return;
        }
        m_folder = std::move(*path);
        // The dialog can have closed the popover: then the folder was the last thing missing.
        if (m_open) {
          rebuild();
        } else {
          save();
        }
      });
    });
  }

  void PageSplit::save() {
    if (m_folder.empty()) {
      pickFolder();
      return;
    }
    preview::HelperClient* helper = m_host.helper();
    if (helper == nullptr || m_parts.empty()) {
      return;
    }
    m_host.window->closePopover();
    const auto failed = [this] { m_host.toast(i18n::tr("viewer.pages.split-failed"), {}, {}); };
    std::error_code ec;
    std::filesystem::path folder = m_folder / m_host.path.stem();
    for (int i = 2; std::filesystem::exists(folder, ec); ++i) {
      folder = m_folder / std::format("{} {}", m_host.path.stem().string(), i);
    }
    if (!roomFor(m_parts.size()) || !std::filesystem::create_directory(folder, ec)) {
      kLog.warn("cannot make {}: {}", folder.string(), ec.message());
      failed();
      return;
    }
    struct Job {
      std::size_t left = 0;
      bool good = true;
    };
    auto job = std::make_shared<Job>(Job{.left = m_parts.size()});
    const auto ended = [this, job, failed, folder, all = m_parts.size(), alive = std::weak_ptr<bool>(m_alive)](bool good) {
      job->good = job->good && good;
      if (--job->left > 0 || alive.expired()) {
        return;
      }
      if (!job->good) {
        failed();
        return;
      }
      kLog.info("split into {} files", all);
      m_host.toast(i18n::tr("viewer.pages.split-done", "count", all, "name", folder.filename().string()), i18n::tr("viewer.copy.show"),
                   [folder] { showInFiles(folder); });
    };
    if (m_parts.size() > 20) {
      m_host.toast(i18n::tr("viewer.pages.split-saving", "count", m_parts.size()), {}, {});
    }
    for (const Part& part : m_parts) {
      const auto file = NewFile::at(folder / (part.name + ".pdf"));
      Order pages;
      for (std::size_t page = part.pages.first; page < part.pages.second; ++page) {
        pages.push_back(static_cast<std::uint32_t>(page));
      }
      const std::size_t bytes = pages.size() * sizeof(std::uint32_t);
      const int list = file ? memfd_create("viewer-pages", MFD_CLOEXEC) : -1;
      if (list < 0 || write(list, pages.data(), bytes) != static_cast<ssize_t>(bytes) || lseek(list, 0, SEEK_SET) != 0) {
        kLog.warn("cannot write a part: {}", std::strerror(errno));
        if (list >= 0) {
          close(list);
        }
        ended(false);
        continue;
      }
      helper->request({.op = preview::op::PagesPick}, list, [](const preview::HelperReply&) {});
      close(list);
      helper->request({.op = preview::op::PagesOut}, file->fd(), [file, ended](const preview::HelperReply& reply) {
        NewFile::finish(file, reply.msg.op == preview::op::Saved, ended);
      });
    }
  }

} // namespace viewer
