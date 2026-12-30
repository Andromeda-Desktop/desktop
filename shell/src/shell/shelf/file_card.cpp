#include "shell/shelf/file_card.h"

#include "core/files/file_info.h"
#include "i18n/i18n.h"
#include "render/core/renderer.h"
#include "tokens/button.h"
#include "tokens/shelf.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/glyph.h"
#include "ui/controls/image.h"
#include "ui/controls/label.h"
#include "ui/files/file_format.h"
#include "ui/files/file_icon.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

namespace shelf {
  namespace {
    constexpr int kLeadPixels = 512;
    constexpr int kCardPixels = 256;

    std::unique_ptr<Label> text(Label** out, const auto& type, ColorRole color, float s) {
      return ui::label({.out = out, .fontSize = type.size * s, .fontWeight = static_cast<FontWeight>(Style::glassWeight(type.weight)),
                        .color = colorSpecFromRole(color), .maxLines = 1, .ellipsize = TextEllipsize::End});
    }
  }

  FileCard::FileCard(float scale) : m_scale(scale) {
    const float s = scale;
    const float side = Tokens::componentButtonHeightM * s;
    addChild(ui::box({.out = &m_ring, .border = colorSpecFromRole(ColorRole::Label1), .borderWidth = 2.0F * s, .visible = false}));
    addChild(ui::box({.out = &m_back}));
    addChild(ui::box({.out = &m_stage, .fill = colorSpecFromRole(ColorRole::Fill1)}));
    auto holder = std::make_unique<Node>();
    m_iconHolder = holder.get();
    addChild(std::move(holder));
    addChild(ui::image({.out = &m_preview, .fit = ImageFit::Cover, .visible = false}));
    addChild(text(&m_when, Tokens::typeFootnote, ColorRole::Label2, s));
    auto name = text(&m_name, Tokens::typeFootnote, ColorRole::Label1, s);
    name->setUseMarkup(true);
    addChild(std::move(name));
    addChild(text(&m_fact, Tokens::typeFootnote, ColorRole::Label2, s));
    addChild(ui::box({.out = &m_open, .fill = colorSpecFromRole(ColorRole::Label1), .radius = side * 0.5F, .visible = false}));
    m_open->addChild(ui::label({.out = &m_openText, .text = i18n::tr("shelf.card.open"), .fontSize = Tokens::typeBody.size * s,
                                .fontWeight = FontWeight::Medium, .color = colorSpecFromRole(ColorRole::View), .maxLines = 1}));
    addChild(ui::box({.out = &m_folder, .fill = colorSpecFromRole(ColorRole::Fill2), .radius = side * 0.5F, .width = side,
                      .height = side, .visible = false}));
    m_folder->addChild(ui::glyph({.out = &m_folderGlyph, .glyph = "folder", .glyphSize = Tokens::sizeSymbol * s,
                                  .color = colorSpecFromRole(ColorRole::Label1)}));
  }

  void FileCard::bind(Look look, File file, bool ring, bool hover) {
    const bool same = m_file.path == file.path && m_look == look;
    m_look = look;
    m_file = std::move(file);
    if (!same) m_hasPreview = m_pending = false;
    const bool lead = look == Look::Lead;
    m_ring->setVisible(ring);
    m_back->setVisible(lead);
    m_back->setFill(colorSpecFromRole(hover ? ColorRole::Fill2 : ColorRole::Fill1));
    m_stage->setFill(colorSpecFromRole(hover && !lead ? ColorRole::Fill2 : ColorRole::Fill1));
    m_open->setVisible(lead);
    m_folder->setVisible(lead);

    m_when->setVisible(lead || look == Look::LeadPicture);
    m_when->setText(m_file.when);
    m_name->setVisible(!picture());
    m_name->setText(fileNameWrapMarkup(m_file.name, true));
    const auto& type = lead ? Tokens::typeTitle3 : Tokens::typeFootnote;
    m_name->setFontSize(type.size * m_scale);
    m_name->setFontWeight(lead ? static_cast<FontWeight>(Tokens::typeTitle3.weight) : FontWeight::Medium);
    m_name->setMaxLines(lead ? 3 : 2);
    m_fact->setVisible(look != Look::Picture);
    std::string fact = look == Look::LeadPicture ? m_file.pixels : std::string{};
    if (!picture() && m_file.info) fact = formatFileSize(m_file.info->size);
    m_fact->setText(fact);
    const auto ink = [&](ColorRole plain) {
      return look == Look::LeadPicture ? fixedColorSpec(rgbHex(0xffffff)) : colorSpecFromRole(plain);
    };
    m_when->setColor(ink(ColorRole::Label2));
    m_fact->setColor(ink(ColorRole::Label2));
    const Color shade = resolveColorSpec(colorSpecFromRole(ColorRole::Shadow, 0.6F));
    const Color clear = rgba(shade.r, shade.g, shade.b, 0.0F);
    m_preview->setScrim({.direction = GradientDirection::Vertical,
                         .stops = {{{0.0F, clear}, {0.7F, clear}, {1.0F, shade}, {1.0F, shade}}},
                         .enabled = look == Look::LeadPicture});
    markLayoutDirty();
  }

  void FileCard::showPreview(Renderer& renderer, TextureHandle preview, bool pending) {
    if (preview.id.valid()) m_preview->setExternalTexture(renderer, preview);
    const bool waits = pending && picture();
    if (preview.id.valid() == m_hasPreview && m_preview->visible() == m_hasPreview && waits == m_pending) return;
    m_hasPreview = preview.id.valid();
    m_pending = waits;
    markLayoutDirty();
  }

  int FileCard::previewPixels() const noexcept {
    return m_look == Look::LeadPicture || m_look == Look::Lead ? kLeadPixels : kCardPixels;
  }

  bool FileCard::overFolderButton(float x, float y) const {
    return m_folder->visible() && x >= m_folder->x() && x <= m_folder->x() + m_folder->width() && y >= m_folder->y() &&
           y <= m_folder->y() + m_folder->height();
  }

  void FileCard::setFolderHover(bool hover) {
    m_folder->setFill(colorSpecFromRole(hover ? ColorRole::Fill3 : ColorRole::Fill2));
  }

  void FileCard::placeIcon(Renderer& renderer, float size, float x, float y, float turn) {
    if (m_icon == nullptr || m_iconSize != size) {
      if (m_icon != nullptr) (void)m_iconHolder->removeChild(m_icon);
      auto icon = std::make_unique<FileIcon>(size);
      m_icon = icon.get();
      m_iconSize = size;
      m_iconInfo.reset();
      m_iconHolder->addChild(std::move(icon));
    }
    if (m_file.info && m_iconInfo != m_file.info) {
      m_icon->bind(renderer, *m_file.info, m_file.path, nullptr);
      m_iconInfo = m_file.info;
    }
    m_iconHolder->setSize(size, size);
    m_iconHolder->setPosition(std::round(x), std::round(y));
    m_iconHolder->setRotation(turn * std::numbers::pi_v<float> / 180.0F);
  }

  void FileCard::placeText(Renderer& renderer, Label& label, float x, float y, float width) {
    label.setMaxWidth(std::max(1.0F, width));
    label.measure(renderer);
    label.setPosition(Style::rtl() ? this->width() - x - label.width() : x, y);
  }

  void FileCard::doLayout(Renderer& renderer) {
    const float s = m_scale;
    const float w = width(), h = height();
    const auto side = [&](float x, float extent) { return Style::rtl() ? w - x - extent : x; };
    const bool lead = m_look == Look::Lead;
    const float radius = Style::scaledRadius(lead || m_look == Look::LeadPicture ? Tokens::radiusR20 : Tokens::radiusR12, s);

    // The part that shows the file: beside the facts, above the name, or all of it.
    const float artW = lead ? Tokens::componentShelfLeadStage * s : w;
    const float artH = lead || picture() ? h : Tokens::componentShelfWellHeight * s;
    const float artX = side(0.0F, artW);
    const float ringH = lead || picture() ? h : artH;
    const float gap = (2.0F + Tokens::spaceP2) * s;
    m_ring->setPosition(-gap, -gap);
    m_ring->setSize(w + gap + gap, ringH + gap + gap);
    m_ring->setRadius(radius + gap);
    m_back->setSize(w, h);
    m_back->setRadius(radius);
    m_stage->setPosition(artX, 0.0F);
    m_stage->setSize(artW, artH);
    m_stage->setRadii(!lead ? Radii(radius) : Style::rtl() ? Radii(0.0F, radius, radius, 0.0F) : Radii(radius, 0.0F, 0.0F, radius));

    m_preview->setVisible(m_hasPreview);
    m_stage->setVisible(!m_hasPreview);
    m_iconHolder->setVisible(!m_hasPreview && !m_pending && m_file.info != nullptr);
    const float inset = lead ? Tokens::spaceP8 * s : 0.0F;
    m_preview->setPosition(artX + inset, inset);
    m_preview->setSize(artW - inset - inset, artH - inset - inset);
    m_preview->setRadius(lead ? Style::scaledRadius(Tokens::radiusR12, s) : radius);
    if (m_iconHolder->visible()) {
      const float icon = (lead ? Tokens::componentShelfLeadIcon : Tokens::componentShelfCellIcon) * s;
      placeIcon(renderer, icon, artX + (artW - icon) * 0.5F, (artH - icon) * 0.5F, lead ? Tokens::componentShelfLeadTilt : 0.0F);
    }

    if (lead) {
      const float x = artW + Tokens::spaceP16 * s;
      const float textW = w - x - Tokens::spaceP12 * s;
      const float button = Tokens::componentButtonHeightM * s;
      const float buttonY = h - Tokens::spaceP12 * s - button;
      placeText(renderer, *m_when, x, Tokens::spaceP12 * s, textW);
      placeText(renderer, *m_name, x, m_when->y() + m_when->height() + Tokens::spaceP2 * s, textW);
      if (m_file.info) {
        // The kind only where all of it fits: the page already names its type.
        const std::string size = formatFileSize(m_file.info->size);
        m_fact->setMaxWidth(0.0F);
        m_fact->setText(fileKindLabel(*m_file.info) + " · " + size);
        m_fact->measure(renderer);
        if (m_fact->width() > textW) m_fact->setText(size);
      }
      placeText(renderer, *m_fact, x, m_name->y() + m_name->height() + Tokens::spaceP2 * s, textW);
      m_folderGlyph->measure(renderer);
      m_folderGlyph->setPosition((button - m_folderGlyph->width()) * 0.5F, (button - m_folderGlyph->height()) * 0.5F);
      m_openText->measure(renderer);
      m_open->setSize(m_openText->width() + (Tokens::spaceP16 + Tokens::spaceP16) * s, button);
      m_open->setPosition(side(x, m_open->width()), buttonY);
      m_openText->setPosition(Tokens::spaceP16 * s, (button - m_openText->height()) * 0.5F);
      m_folder->setPosition(side(x + m_open->width() + Tokens::spaceP8 * s, button), buttonY);
    } else if (m_look == Look::LeadPicture) {
      const float x = Tokens::spaceP12 * s;
      m_fact->measure(renderer);
      const float y = h - Tokens::spaceP12 * s - m_fact->height();
      placeText(renderer, *m_when, x, y, w - 3.0F * x - m_fact->width());
      placeText(renderer, *m_fact, w - x - m_fact->width(), y, w);
    } else if (m_look == Look::Card) {
      const float x = Tokens::spaceP2 * s;
      placeText(renderer, *m_name, x, artH + Tokens::spaceP8 * s, w - 2.0F * x);
      placeText(renderer, *m_fact, x, m_name->y() + m_name->height(), w - 2.0F * x);
    }
    Node::doLayout(renderer);
  }
}
