#include "keep_reading.h"
#include "new_document.h"
#include "notes_view.h"

#include "app/app_window.h"
#include "app/command_table.h"
#include "core/deferred_call.h"
#include "i18n/i18n.h"
#include "render/scene/input_area.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"
#include "ui/controls/scroll_view.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "tokens/sidebar.h"

#include <algorithm>
#include <cmath>
#include <glib.h>
#include <utility>

// The start page of Office: a window of it without a document.
namespace viewer {

  namespace {
    constexpr float kPaperWidth = 84.0F;
    constexpr float kPaperHeight = 118.0F;
    constexpr float kNewWidth = 136.0F; // at least
    constexpr float kNewMost = 176.0F;
    constexpr float kRowHeight = 60.0F;
    constexpr float kRowPaper = 44.0F;

    float newHeight() { return Tokens::spaceP16 + kPaperHeight + Tokens::spaceP12 + Tokens::typeBody.line + Tokens::typeFootnote.line + Tokens::spaceP12; }

    bool isPdfFile(const std::filesystem::path& path) { return g_ascii_strcasecmp(path.extension().c_str(), ".pdf") == 0; }
    bool isDocument(const std::filesystem::path& path) { return g_ascii_strncasecmp(path.extension().c_str(), ".do", 3) == 0; }

    std::unique_ptr<Label> heading(std::string text, float s) {
      return ui::label({.text = std::move(text), .fontSize = Tokens::typeTitle2.size * s, .fontWeight = FontWeight::SemiBold, .maxLines = 1});
    }
  } // namespace

  std::unique_ptr<Node> KeepReading::buildNew(std::size_t index, float width, const std::string& title, const std::string& note) {
    const float s = m_window.uiScale();
    Cover& cover = m_covers[index];
    cover.fresh = cover.centered = true;
    cover.width = kPaperWidth * s;
    cover.height = kPaperHeight * s;
    cover.left = (width - cover.width) / 2.0F;
    cover.top = Tokens::spaceP16 * s;
    auto area = coverArea(index, width, newHeight() * s, title, note);
    area->addChild(ui::box({.out = &cover.back, .radius = Style::scaledRadius(Tokens::radiusR12, s), .width = width, .height = newHeight() * s}));
    area->addChild(coverCard(cover, Style::scaledRadius(Tokens::radiusR4, s)));
    if (index == 0) { // the empty page
      const float side = Tokens::spaceP24 * s;
      auto plus = ui::glyph({.glyph = std::string("plus"), .glyphSize = side, .color = fixedColorSpec(rgbHex(0x5F6368))});
      plus->setPosition((width - side) / 2.0F, cover.top + (cover.height - side) / 2.0F);
      area->addChild(std::move(plus));
    }
    float y = cover.top + cover.height + Tokens::spaceP12 * s;
    const auto label = [&](const std::string& text, float size, float line, ColorRole color, FontWeight weight) {
      const float room = width - 2.0F * Tokens::spaceP8 * s;
      auto node = ui::label({.text = text, .fontSize = size * s, .fontWeight = weight, .color = colorSpecFromRole(color), .width = room,
                             .maxLines = 1, .textAlign = TextAlign::Center, .ellipsize = TextEllipsize::End});
      node->setPosition(Tokens::spaceP8 * s, y);
      y += line * s;
      area->addChild(std::move(node));
    };
    label(title, Tokens::typeBody.size, Tokens::typeBody.line, ColorRole::Label1, FontWeight::SemiBold);
    label(note, Tokens::typeFootnote.size, Tokens::typeFootnote.line, ColorRole::Label2, FontWeight::Normal);
    place(cover, kPaperWidth / kPaperHeight);
    mark(cover);
    return area;
  }

  std::unique_ptr<Node> KeepReading::buildRow(std::size_t index, float width) {
    const float s = m_window.uiScale();
    Cover& cover = m_covers[index];
    const float pad = Tokens::spaceP12 * s;
    cover.centered = true;
    cover.width = cover.height = kRowPaper * s;
    cover.left = Style::rtl() ? width - pad - cover.width : pad;
    cover.top = (kRowHeight - kRowPaper) / 2.0F * s;
    const std::string name = cover.entry.path.filename().string();
    const std::string about = cover.entry.pages > 0
        ? i18n::tr("viewer.keep-reading.page", "page", std::min(cover.entry.page + 1, cover.entry.pages), "count", cover.entry.pages)
        : cover.entry.path.parent_path().filename().string();
    auto area = coverArea(index, width, kRowHeight * s, name, about);
    area->addChild(ui::box({.out = &cover.back, .radius = Style::scaledRadius(Tokens::radiusR12, s), .width = width, .height = kRowHeight * s}));
    area->addChild(coverCard(cover, Style::scaledRadius(Tokens::radiusR4, s)));
    auto line = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * s, .width = width, .height = kRowHeight * s});
    const float words = pad + cover.width + pad;
    line->setPadding(0.0F, Style::rtl() ? words : pad, 0.0F, Style::rtl() ? pad : words);
    auto both = ui::column({.align = FlexAlign::Stretch, .flexGrow = 1.0F});
    both->addChild(ui::label({.text = name, .fontSize = Tokens::typeBody.size * s, .fontWeight = FontWeight::SemiBold, .maxLines = 1,
                              .ellipsize = TextEllipsize::Middle}));
    both->addChild(ui::label({.text = about, .fontSize = Tokens::typeFootnote.size * s, .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1,
                              .ellipsize = TextEllipsize::End}));
    line->addChild(std::move(both));
    line->addChild(ui::label({.text = dayText(cover.entry.time), .fontSize = Tokens::typeFootnote.size * s, .color = colorSpecFromRole(ColorRole::Label2),
                              .maxLines = 1}));
    area->addChild(std::move(line));
    place(cover, kPaperWidth / kPaperHeight);
    mark(cover);
    return area;
  }

  std::unique_ptr<Node> KeepReading::buildStart(float width, float height) {
    m_covers.clear();
    lookForGone();
    const float s = m_window.uiScale();
    const float inset = Tokens::spaceP24 * s;
    const float room = width - 2.0F * inset;
    const std::vector<Starter> first = starters();
    auto entries = readingList(remembered(), m_gone);
    const bool any = !entries.empty();
    std::erase_if(entries, [kind = m_kind](const ReadingEntry& entry) {
      return (kind == Kind::Documents && !isDocument(entry.path)) || (kind == Kind::Pdfs && !isPdfFile(entry.path));
    });
    m_covers.resize(first.size() + entries.size());

    auto scroll = ui::scrollView({.viewportPaddingH = inset, .viewportPaddingV = Tokens::spaceP16 * s});
    scroll->setSize(width, height);
    Flex& page = *scroll->content();
    page.setAlign(FlexAlign::Stretch);
    page.setGap(Tokens::spaceP12 * s);
    if (!first.empty()) {
      page.addChild(heading(i18n::tr("viewer.start.new"), s));
      const float gap = Tokens::spaceP12 * s;
      const auto columns = static_cast<std::size_t>(
          std::clamp(std::floor((room + gap) / (kNewWidth * s + gap)), 1.0F, static_cast<float>(first.size())));
      const float each = std::min(kNewMost * s, std::floor((room - static_cast<float>(columns - 1) * gap) / static_cast<float>(columns)));
      for (std::size_t at = 0; at < first.size(); at += columns) {
        auto row = ui::row({.align = FlexAlign::Start, .gap = gap});
        for (std::size_t i = at; i < std::min(first.size(), at + columns); ++i) {
          m_covers[i].entry.path = first[i].path;
          row->addChild(buildNew(i, each, first[i].name, first[i].note));
        }
        page.addChild(std::move(row));
      }
    }
    auto go = ui::row({.align = FlexAlign::Center});
    go->setPadding(Tokens::spaceP16 * s, 0.0F, 0.0F, 0.0F);
    go->addChild(heading(i18n::tr("viewer.start.go-on"), s));
    page.addChild(std::move(go));
    if (entries.empty()) {
      page.addChild(ui::label({.text = i18n::tr(any ? "viewer.start.none-of-kind" : "viewer.start.none"), .fontSize = Tokens::typeBody.size * s,
                               .color = colorSpecFromRole(ColorRole::Label2), .width = room, .maxLines = 3}));
    }
    auto rows = ui::column({.align = FlexAlign::Start});
    for (std::size_t i = 0; i < entries.size(); ++i) {
      m_covers[first.size() + i].entry = std::move(entries[i]);
      rows->addChild(buildRow(first.size() + i, room));
    }
    page.addChild(std::move(rows));
    // The pictures need the renderer, which the next frame has.
    DeferredCall::callLaterIfAlive(m_alive, [this] { loadCovers(); });
    return scroll;
  }

  std::unique_ptr<Node> KeepReading::buildStartSidebar(float width) {
    const float s = m_window.uiScale();
    auto side = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * s});
    const auto row = [&](const char* glyph, std::string text, bool on, std::string tip, std::function<void()> run) {
      side->addChild(ui::button({.text = std::move(text), .glyph = std::string(glyph), .fontSize = Style::fontSizeCaption * s,
                                 .glyphSize = Tokens::sizeSymbolInline * s, .selected = on, .contentAlign = ButtonContentAlign::Start, .variant = ButtonVariant::Ghost,
                                 .tooltip = std::move(tip), .paddingV = 0.0F, .paddingH = Tokens::spaceP8 * s,
                                 .radius = Style::scaledRadius(Tokens::componentSidebarRowRadius, s), .width = width,
                                 .height = Tokens::componentSidebarRow * s, .onClick = std::move(run),
                                 .configure = [on](Button& button) { button.label()->setFontWeight(on ? FontWeight::SemiBold : FontWeight::Normal); }}));
    };
    const auto kind = [this](Kind to) {
      return [this, to] {
        DeferredCall::callLaterIfAlive(m_alive, [this, to] {
          if (std::exchange(m_kind, to) != to) {
            detach();
            m_window.requestRebuild();
          }
        });
      };
    };
    row("home", i18n::tr("viewer.start.start"), m_kind == Kind::All, {}, kind(Kind::All));
    row("folder-open", i18n::tr("viewer.start.open"), false, "Ctrl+O", [this] { m_window.commands().run("file.open"); });
    auto head = ui::row({.align = FlexAlign::End, .height = Tokens::componentSidebarRow * s});
    head->setPadding(0.0F, Tokens::spaceP8 * s, Tokens::spaceP4 * s, Tokens::spaceP8 * s);
    head->addChild(ui::label({.text = i18n::tr("viewer.start.kinds"), .fontSize = Tokens::typeFootnote.size * s, .fontWeight = FontWeight::SemiBold,
                              .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1}));
    side->addChild(std::move(head));
    row("file-text", i18n::tr("viewer.start.documents"), m_kind == Kind::Documents, {}, kind(Kind::Documents));
    row("file-type-pdf", i18n::tr("viewer.start.pdfs"), m_kind == Kind::Pdfs, {}, kind(Kind::Pdfs));
    return side;
  }

} // namespace viewer
