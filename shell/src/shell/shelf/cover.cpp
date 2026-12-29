#include "shell/shelf/cover.h"

#include "core/files/file_info.h"
#include "i18n/i18n.h"
#include "render/animation/animation_manager.h"
#include "render/core/renderer.h"
#include "tokens/shelf.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/flex.h"
#include "ui/controls/glyph.h"
#include "ui/controls/image.h"
#include "ui/controls/label.h"
#include "ui/files/file_format.h"
#include "ui/files/file_icon.h"
#include "ui/style.h"
#include "util/string_utils.h"

#include <algorithm>
#include <cmath>
#include <glib.h>
#include <map>
#include <string_view>
#include <utility>

namespace shelf {
  namespace {
    constexpr int kBookPixels = 256;
    constexpr int kPicturePixels = 384;
    constexpr float kLetterRatio = 1.2F; // the site's letter against its line

    // Paper stays white and ink dark in both schemes, as on the file icons.
    constexpr std::uint32_t kPaper = 0xffffff, kInk = 0x2b2f3a, kFaint = 0xc3c8d2, kSlate = 0x1f232c, kSlateInk = 0xc9d1df;

    // Cloth of a book, by what the file is. Quiet on purpose, so that a screen at rest stays nearly colourless
    // (rulebook 1.3) while a row still sorts itself by eye; white on each reads at 5.4:1 or better.
    enum class Cloth : std::uint8_t { Plain, Document, Sheet, Slides, Pdf, Archive, Code, Sound, Video, Link };
    std::uint32_t clothColor(Cloth cloth) {
      switch (cloth) {
      case Cloth::Plain: return 0x555b69;
      case Cloth::Document: return 0x3f5a80;
      case Cloth::Sheet: return 0x3a6850;
      case Cloth::Slides: return 0x7d4f66;
      case Cloth::Pdf: return 0x86484a;
      case Cloth::Archive: return 0x6f5b3d;
      case Cloth::Code: return 0x4f4d7c;
      case Cloth::Sound: return 0x80563f;
      case Cloth::Video: return 0x4a4660;
      case Cloth::Link: return 0x37626e;
      }
      return 0x555b69;
    }

    Cloth clothOf(const Cover::Item& item) {
      if (item.kind == Kind::Link) return Cloth::Link;
      if (item.kind == Kind::Text || (item.info && item.info->isDir)) return Cloth::Plain;
      static const std::map<std::string, Cloth, std::less<>> kByEnding{
          {"pdf", Cloth::Pdf},      {"doc", Cloth::Document}, {"docx", Cloth::Document}, {"odt", Cloth::Document},
          {"rtf", Cloth::Document}, {"xls", Cloth::Sheet},    {"xlsx", Cloth::Sheet},    {"ods", Cloth::Sheet},
          {"csv", Cloth::Sheet},    {"ppt", Cloth::Slides},   {"pptx", Cloth::Slides},   {"odp", Cloth::Slides},
          {"zip", Cloth::Archive},  {"7z", Cloth::Archive},   {"tar", Cloth::Archive},   {"gz", Cloth::Archive},
          {"tgz", Cloth::Archive},  {"xz", Cloth::Archive},   {"zst", Cloth::Archive},   {"rar", Cloth::Archive},
          {"bz2", Cloth::Archive},  {"deb", Cloth::Archive},  {"rpm", Cloth::Archive},   {"iso", Cloth::Archive},
          {"md", Cloth::Plain},     {"txt", Cloth::Plain},    {"log", Cloth::Plain},
      };
      // By name, so a file on a drive that is away keeps its look.
      const auto name = item.path.filename().string();
      const auto dot = name.rfind('.');
      if (dot != std::string::npos && dot != 0) {
        if (const auto known = kByEnding.find(StringUtils::toLower(name.substr(dot + 1))); known != kByEnding.end()) return known->second;
      }
      if (!item.info) return Cloth::Plain;
      const auto& type = item.info->contentType;
      if (type.starts_with("audio/")) return Cloth::Sound;
      if (type.starts_with("video/")) return Cloth::Video;
      if (type.starts_with("image/")) return Cloth::Plain;
      return hasFirstPage(*item.info) ? Cloth::Code : Cloth::Plain;
    }

    const char* actGlyph(Cover::Act act) {
      switch (act) {
      case Cover::Act::Keep: return "inbox";
      case Cover::Act::Reveal: return "folder";
      case Cover::Act::Remove: return "x";
      }
      return "x";
    }
  }

  Cover::Cover(float scale) : m_scale(scale) {
    const float s = scale;
    const auto holder = [](Node& parent, Node** out) {
      auto node = std::make_unique<Node>();
      *out = node.get();
      parent.addChild(std::move(node));
    };
    addChild(ui::box({.out = &m_foot, .fill = colorSpecFromRole(ColorRole::Shadow, 0.55F)}));
    holder(*this, &m_stand);
    m_stand->addChild(ui::box({.out = &m_ring, .border = focusRingColorSpec(), .borderWidth = 2.0F * s, .visible = false}));
    m_stand->addChild(ui::box({.out = &m_shadow, .fill = colorSpecFromRole(ColorRole::Shadow, 0.4F)}));
    holder(*m_stand, &m_book);
    m_book->setClipChildren(true);
    m_book->addChild(ui::box({.out = &m_paper}));
    m_book->addChild(ui::image({.out = &m_preview, .fit = ImageFit::Cover, .visible = false}));
    holder(*m_book, &m_art);
    m_book->addChild(ui::label({.out = &m_print, .fontSize = Tokens::componentShelfCoverPrint * s, .visible = false}));
    holder(*m_book, &m_iconHolder);
    m_book->addChild(ui::box({.out = &m_band}));
    m_book->addChild(ui::label({.out = &m_name, .fontSize = Tokens::typeCaption.size * s, .fontWeight = FontWeight::SemiBold,
                                .color = fixedColorSpec(rgbHex(kPaper)), .maxLines = 3, .ellipsize = TextEllipsize::Middle}));
    m_name->setUseMarkup(true);
    m_book->addChild(ui::box({.out = &m_hinge, .fill = fixedColorSpec(rgba(0.0F, 0.0F, 0.0F, 0.22F))}));
    m_book->addChild(ui::box({.out = &m_badge, .fill = fixedColorSpec(rgba(0.0F, 0.0F, 0.0F, 0.66F)), .visible = false}));
    m_badge->addChild(ui::label({.out = &m_badgeText, .fontSize = Tokens::typeCaption.size * s, .fontWeight = FontWeight::SemiBold,
                                 .color = fixedColorSpec(rgbHex(kPaper)), .maxLines = 1}));
    for (auto& button : m_buttons) {
      m_stand->addChild(ui::box({.out = &button.back, .fill = colorSpecFromRole(ColorRole::Popover),
                                 .border = colorSpecFromRole(ColorRole::Stroke), .borderWidth = 1.0F, .visible = false}));
      button.back->addChild(ui::glyph({.out = &button.glyph, .glyph = "x", .glyphSize = Tokens::sizeSymbolInline * s,
                                       .color = colorSpecFromRole(ColorRole::Label1)}));
    }
    auto place = ui::column({.out = &m_place, .align = FlexAlign::Center, .justify = FlexJustify::Center,
                             .gap = Tokens::spaceP4 * s, .fill = colorSpecFromRole(ColorRole::Fill1),
                             .radius = Style::scaledRadius(Tokens::radiusR8, s), .border = colorSpecFromRole(ColorRole::Label3),
                             .borderWidth = 1.0F, .visible = false});
    place->setBorderDash(Tokens::spaceP4 * s, Tokens::spaceP4 * s);
    place->addChild(ui::glyph({.glyph = "inbox", .glyphSize = Tokens::sizeSymbol * s, .color = colorSpecFromRole(ColorRole::Label1)}));
    place->addChild(ui::label({.text = i18n::tr("shelf.place"), .fontSize = Tokens::typeCaption.size * s,
                               .color = colorSpecFromRole(ColorRole::Label1),
                               .maxWidth = (Tokens::componentShelfCoverWidth - 2.0F * Tokens::spaceP4) * s, .maxLines = 3,
                               .textAlign = TextAlign::Center}));
    addChild(std::move(place));
  }

  void Cover::bind(Item item, bool ring, bool hover) {
    const bool same = m_item.path == item.path && m_item.look == item.look && m_item.kind == item.kind && m_item.info == item.info;
    m_item = std::move(item);
    if (!same) {
      m_hasPreview = m_pending = false;
      m_page.reset();
    }
    const bool place = m_item.look == Look::Place;
    m_stand->setVisible(!place);
    m_foot->setVisible(!place);
    m_place->setVisible(place);
    m_place->setFill(colorSpecFromRole(place && hover ? ColorRole::Fill2 : ColorRole::Fill1));
    m_ring->setVisible(ring);
    const bool book = m_item.look == Look::Book;
    m_band->setVisible(book);
    m_name->setVisible(book);
    m_hinge->setVisible(book);
    m_band->setFill(rgbHex(clothColor(clothOf(m_item))));
    const bool ending = m_item.kind == Kind::File && m_item.info && !m_item.info->isDir;
    m_name->setText(fileNameWrapMarkup(m_item.name, ending));
    if (m_hover != hover) {
      m_hover = hover;
      lift(hover);
    }
    for (std::size_t i = 0; i < m_buttons.size(); ++i) {
      const bool shown = hover && i < m_item.acts.size();
      m_buttons[i].back->setVisible(shown);
      if (shown) m_buttons[i].glyph->setGlyph(actGlyph(m_item.acts[i]));
    }
    markLayoutDirty();
  }

  void Cover::lift(bool up) {
    const auto place = [this](float y) { m_stand->setTranslation(0.0F, y); };
    const float target = up ? -Tokens::componentShelfCoverLift * m_scale : 0.0F;
    auto* motion = animationManager();
    if (motion == nullptr) return place(target);
    m_lift = motion->drive(m_lift, m_stand->translationY(), target, Style::spring(Tokens::springSnap), place,
                           [this, place, target] { m_lift = 0; place(target); }, m_stand, 0.0F, Unit::Px, true);
  }

  void Cover::showPreview(Renderer& renderer, TextureHandle preview, bool pending, const FirstPage* page) {
    if (preview.id.valid()) {
      m_preview->setExternalTexture(renderer, preview);
      m_previewW = preview.width;
      m_previewH = preview.height;
    }
    const bool has = preview.id.valid(), waits = pending && m_item.look == Look::Picture;
    if (has == m_hasPreview && waits == m_pending && (page != nullptr) == m_page.has_value()) return;
    m_hasPreview = has;
    m_pending = waits;
    m_page = page != nullptr ? std::optional(*page) : std::nullopt;
    markLayoutDirty();
  }

  int Cover::previewPixels() const noexcept {
    if (m_item.look == Look::Place || m_item.kind != Kind::File || !m_item.info || m_item.info->isDir) return 0;
    return m_item.look == Look::Picture ? kPicturePixels : kBookPixels;
  }

  LayoutRect Cover::buttonRect(std::size_t at) const {
    const float s = m_scale;
    const float side = Tokens::sizeControlS * s, edge = Tokens::spaceP4 * s;
    const float step = static_cast<float>(at) * (side + edge);
    const float top = height() - m_book->height();
    const float x = Style::rtl() ? edge + step : width() - edge - side - step;
    return {.x = x, .y = top + edge, .width = side, .height = side};
  }

  std::optional<Cover::Act> Cover::actAt(float x, float y) const {
    for (std::size_t i = 0; i < std::min(m_item.acts.size(), m_buttons.size()); ++i) {
      const auto r = buttonRect(i);
      if (x >= r.x && x < r.x + r.width && y + Tokens::componentShelfCoverLift * m_scale >= r.y && y < r.y + r.height) return m_item.acts[i];
    }
    return std::nullopt;
  }

  void Cover::setActHover(std::optional<Act> act) {
    for (std::size_t i = 0; i < std::min(m_item.acts.size(), m_buttons.size()); ++i) {
      m_buttons[i].back->setFill(colorSpecFromRole(act == m_item.acts[i] ? ColorRole::SolidRegular : ColorRole::Popover));
    }
  }

  Cover::Drawn Cover::drawn() const {
    if (m_hasPreview || m_item.look != Look::Book) return Drawn::None;
    if (m_item.kind == Kind::Link) return Drawn::Letter;
    if (m_item.kind == Kind::Text) return Drawn::None;
    if (m_page) return m_page->kind == FirstPage::Kind::Sound ? Drawn::Levels : Drawn::None;
    if (m_item.info && m_item.info->isDir) return Drawn::Icon;
    switch (clothOf(m_item)) {
    case Cloth::Document:
    case Cloth::Pdf: return Drawn::Lines;
    case Cloth::Sheet: return Drawn::Grid;
    case Cloth::Slides: return Drawn::Slide;
    case Cloth::Archive: return Drawn::Zip;
    default: return m_item.info ? Drawn::Icon : Drawn::None;
    }
  }

  Box& Cover::mark(std::size_t& used, float x, float y, float w, float h, const Color& color, float radius) {
    if (used == m_marks.size()) m_marks.push_back(static_cast<Box*>(m_art->addChild(ui::box({}))));
    Box& box = *m_marks[used++];
    box.setPosition(x, y);
    box.setSize(w, h);
    box.setFill(color);
    box.setRadius(radius);
    box.setVisible(true);
    return box;
  }

  // The page while nothing of the file itself can show: what kind of page it is, in a few plain shapes.
  void Cover::drawPage(Renderer& renderer, float w, float h) {
    const float s = m_scale;
    const Color cloth = rgbHex(clothColor(clothOf(m_item)));
    const auto tint = [&](float share) {
      return rgba(cloth.r + (1.0F - cloth.r) * share, cloth.g + (1.0F - cloth.g) * share, cloth.b + (1.0F - cloth.b) * share, 1.0F);
    };
    const Color faint = rgbHex(kFaint);
    const float left = Tokens::spaceP12 * s, right = Tokens::spaceP8 * s, inner = w - left - right;
    const float bar = Tokens::spaceP2 * s, row = Tokens::spaceP8 * s;
    std::size_t used = 0;
    const auto kind = drawn();
    Color paper = rgbHex(kPaper);
    switch (kind) {
    case Drawn::Lines: {
      constexpr std::array widths{0.62F, 1.0F, 0.9F, 0.96F, 0.5F};
      for (std::size_t i = 0; i < widths.size(); ++i) {
        const float y = row + static_cast<float>(i) * row;
        (void)mark(used, left, y, inner * widths[i], i == 0 ? bar * 2.0F : bar, i == 0 ? tint(0.15F) : faint, bar * 0.5F);
      }
      break;
    }
    case Drawn::Grid: {
      (void)mark(used, 0.0F, 0.0F, w, row, tint(0.1F));
      for (int i = 1; i < 6; ++i) (void)mark(used, 0.0F, row + static_cast<float>(i) * row, w, s, faint);
      for (int i = 1; i < 4; ++i) (void)mark(used, w * static_cast<float>(i) * 0.25F, row, s, h, faint);
      break;
    }
    case Drawn::Slide:
      paper = tint(0.72F);
      (void)mark(used, left, row, inner * 0.8F, bar * 2.0F, tint(0.0F), bar * 0.5F);
      (void)mark(used, left, row * 2.0F, inner * 0.5F, bar, tint(0.3F), bar * 0.5F);
      (void)mark(used, left, row * 3.0F, inner * 0.42F, h - row * 4.0F, tint(0.45F), bar);
      (void)mark(used, left + inner * 0.5F, row * 3.0F, inner * 0.5F, h - row * 4.0F, tint(0.3F), bar);
      break;
    case Drawn::Zip:
      paper = tint(0.55F);
      for (int i = 0; static_cast<float>(i) * bar * 3.0F < h; ++i) {
        const float x = w * 0.5F - (i % 2 == 0 ? bar * 2.0F : 0.0F);
        (void)mark(used, x, static_cast<float>(i) * bar * 3.0F, bar * 2.0F, bar * 1.5F, tint(0.0F));
      }
      break;
    case Drawn::Levels: {
      paper = tint(0.62F);
      const float step = inner / static_cast<float>(m_page->levels.size());
      const float tall = h - row * 2.0F;
      for (std::size_t i = 0; i < m_page->levels.size(); ++i) {
        const float high = std::max(bar, tall * m_page->levels[i]);
        (void)mark(used, left + static_cast<float>(i) * step, (h - high) * 0.5F, step * 0.5F, high, tint(0.0F), step * 0.25F);
      }
      break;
    }
    case Drawn::Letter: {
      paper = tint(0.72F);
      const float side = Tokens::sizeControlM * s;
      (void)mark(used, (w - side) * 0.5F + s, (h - side) * 0.5F, side, side, tint(0.1F), side * 0.5F);
      break;
    }
    case Drawn::Icon: paper = tint(0.8F); break;
    case Drawn::None: break;
    }
    if (m_item.look == Look::Picture && !m_hasPreview) {
      const float frame = Tokens::spaceP4 * s;
      (void)mark(used, frame, frame, w - frame * 2.0F, h - frame * 2.0F, faint);
    }
    if (m_page && m_page->kind == FirstPage::Kind::Code) paper = rgbHex(kSlate);
    m_paper->setFill(paper);
    for (std::size_t i = used; i < m_marks.size(); ++i) m_marks[i]->setVisible(false);
    m_art->setVisible(!m_hasPreview);

    m_iconHolder->setVisible(kind == Drawn::Icon);
    if (kind == Drawn::Icon) {
      const float side = Tokens::sizeControlM * s;
      if (m_icon == nullptr) {
        auto icon = std::make_unique<FileIcon>(side);
        m_icon = static_cast<FileIcon*>(m_iconHolder->addChild(std::move(icon)));
      }
      if (m_iconInfo != m_item.info) {
        m_icon->bind(renderer, *m_item.info, m_item.path, nullptr);
        m_iconInfo = m_item.info;
      }
      m_iconHolder->setPosition((w - side) * 0.5F + s, (h - side) * 0.5F);
    }

    const bool letter = kind == Drawn::Letter, note = m_item.kind == Kind::Text;
    const bool print = !m_hasPreview && (letter || note || (m_page && !m_page->text.empty()));
    m_print->setVisible(print);
    if (!print) return;
    const bool code = m_page && m_page->kind == FirstPage::Kind::Code;
    const float size = letter ? Tokens::typeHeadline.size * kLetterRatio : Tokens::componentShelfCoverPrint;
    m_print->setFontSize(size * s);
    m_print->setFontFamily(code ? "monospace" : "");
    m_print->setFontWeight(letter ? FontWeight::SemiBold : FontWeight::Medium);
    m_print->setColor(rgbHex(letter ? kPaper : code ? kSlateInk : kInk));
    m_print->setMaxWidth(letter ? 0.0F : w - left - Tokens::spaceP4 * s);
    m_print->setMaxLines(letter ? 1 : static_cast<int>(h / (Tokens::componentShelfCoverPrint * s)));
    if (letter) {
      const auto* site = m_item.text.c_str();
      const auto first = m_item.text.empty() ? U'?' : g_unichar_toupper(g_utf8_get_char_validated(site, -1));
      gchar bytes[6]{};
      const auto count = g_unichar_validate(first) ? g_unichar_to_utf8(first, bytes) : 0;
      m_print->setText(count > 0 ? std::string_view(bytes, static_cast<std::size_t>(count)) : std::string_view("?"));
    } else {
      m_print->setText(note ? m_item.text : m_page->text);
    }
    m_print->measure(renderer);
    if (letter) m_print->setPosition((w - m_print->width()) * 0.5F + s, (h - m_print->height()) * 0.5F);
    else m_print->setPosition(left, Tokens::spaceP8 * s);
  }

  void Cover::doLayout(Renderer& renderer) {
    const float s = m_scale, w = width();
    const bool picture = m_item.look == Look::Picture;
    const float tall = std::min(height() - Tokens::componentShelfCoverLift * s,
                                (picture ? Tokens::componentShelfFrameHeight : Tokens::componentShelfCoverHeight) * s);
    const float top = height() - tall;
    if (m_item.look == Look::Place) {
      m_place->setPosition(0.0F, top);
      m_place->setSize(w, tall);
      m_place->layout(renderer);
      return;
    }
    const float hinge = Style::scaledRadius(Tokens::radiusR4, s), edge = picture ? hinge : Style::scaledRadius(Tokens::radiusR8, s);
    const Radii corners = Style::rtl() ? Radii(edge, hinge, hinge, edge) : Radii(hinge, edge, edge, hinge);
    const float foot = Tokens::spaceP4 * s;
    m_foot->setPosition(foot, height() - foot * 1.5F);
    m_foot->setSize(w - foot * 2.0F, foot * 2.0F);
    m_foot->setRadius(foot);
    m_foot->setGlow(foot);
    m_stand->setSize(w, height());
    const float gap = (2.0F + Tokens::spaceP2) * s;
    m_ring->setPosition(-gap, top - gap);
    m_ring->setSize(w + gap + gap, tall + gap + gap);
    m_ring->setRadius(edge + gap);
    m_shadow->setPosition(0.0F, top + s);
    m_shadow->setSize(w, tall);
    m_shadow->setRadii(corners);
    m_shadow->setShadow(foot, s);
    m_book->setPosition(0.0F, top);
    m_book->setSize(w, tall);
    m_book->setClipRadii(corners);
    m_paper->setSize(w, tall);

    // On a short panel the band gives up its second line first; the page only shrinks once one line is left.
    const float oneLine = (Tokens::typeFootnote.line + Tokens::spaceP4) * s;
    const float bandH = picture ? 0.0F
                                : std::clamp(tall - Tokens::componentShelfCoverPage * s, oneLine,
                                             (Tokens::componentShelfCoverHeight - Tokens::componentShelfCoverPage) * s);
    const float pageH = std::max(1.0F, tall - bandH);
    drawPage(renderer, w, pageH);
    const float frame = picture ? Tokens::spaceP4 * s : 0.0F;
    m_preview->setVisible(m_hasPreview);
    m_preview->setPosition(frame, frame);
    m_preview->setSize(w - frame * 2.0F, pageH - frame * 2.0F);
    if (m_hasPreview && m_previewW > 0 && m_previewH > 0) {
      // A page shows its head, not its middle.
      const float shown = (pageH / w) * static_cast<float>(m_previewW) / static_cast<float>(m_previewH);
      m_preview->setUvRect(!picture && m_previewH > m_previewW && shown < 1.0F ? std::array{0.0F, 0.0F, 1.0F, shown}
                                                                               : std::array{0.0F, 0.0F, 1.0F, 1.0F});
      m_preview->setFit(!picture && m_previewH > m_previewW && shown < 1.0F ? ImageFit::Stretch : ImageFit::Cover);
    }
    if (!picture) {
      const float hingeW = Tokens::spaceP4 * s;
      const float left = hingeW + Tokens::spaceP4 * s, right = Tokens::spaceP4 * s;
      m_band->setPosition(0.0F, pageH);
      m_band->setSize(w, bandH);
      m_hinge->setPosition(Style::rtl() ? w - hingeW : hingeW - s, 0.0F);
      m_hinge->setSize(s, tall);
      m_name->setMaxWidth(w - left - right);
      // As many lines as the band holds in the font of the day.
      for (int lines = 3; lines > 0; --lines) {
        m_name->setMaxLines(lines);
        m_name->measure(renderer);
        if (m_name->height() <= bandH - Tokens::spaceP2 * s) break;
      }
      m_name->setPosition(Style::rtl() ? w - left - m_name->width() : left, pageH + Tokens::spaceP2 * s);
    }

    const bool badge = m_page && m_page->kind == FirstPage::Kind::Sound && !m_page->duration.empty();
    m_badge->setVisible(badge && !m_hover);
    if (badge) {
      m_badgeText->setText(m_page->duration);
      m_badgeText->measure(renderer);
      const float padX = Tokens::spaceP4 * s;
      const float badgeW = m_badgeText->width() + padX * 2.0F, badgeH = Tokens::typeCaption.line * s;
      m_badge->setSize(badgeW, badgeH);
      m_badge->setRadius(badgeH * 0.5F);
      m_badge->setPosition(Style::rtl() ? padX : w - badgeW - padX, pageH - badgeH - padX);
      m_badgeText->setPosition(padX, (badgeH - m_badgeText->height()) * 0.5F);
    }
    for (std::size_t i = 0; i < m_buttons.size(); ++i) {
      auto& button = m_buttons[i];
      if (!button.back->visible()) continue;
      const auto r = buttonRect(i);
      button.back->setPosition(r.x, r.y);
      button.back->setSize(r.width, r.height);
      button.back->setRadius(r.width * 0.5F);
      button.glyph->measure(renderer);
      button.glyph->setPosition((r.width - button.glyph->width()) * 0.5F, (r.height - button.glyph->height()) * 0.5F);
    }
    Node::doLayout(renderer);
  }
}
