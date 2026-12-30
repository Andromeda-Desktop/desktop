#include "ui/controls/context_menu.h"

#include "core/ui_phase.h"
#include "render/scene/input_area.h"
#include "ui/app_icon.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "render/scene/accessible.h"
#include "tokens/menu.h"

#include <algorithm>
#include <cmath>
#include "core/input/input_codes.h"

namespace {

  TOKENS_LIVE(kMenuPadding, Tokens::spaceP4); // rulebook 9.9: p 4, so item text sits 12 from the menu edge
  TOKENS_LIVE(kItemHeight, Tokens::componentMenuItem);
  TOKENS_LIVE(kSeparatorHeight, Tokens::componentMenuSeparator); // rulebook 9.9: an 8 high block
  TOKENS_LIVE(kTwoLineItemHeight, Tokens::componentMenuItemTwoLine);
  TOKENS_LIVE(kHeaderHeight, Tokens::componentMenuHeader);
  TOKENS_LIVE(kHeaderFontSize, Tokens::typeCaption.size);
  constexpr float kItemGap = 0.0F;
  // Rulebook 9.9: items in body type, shortcuts one step down in footnote.
  TOKENS_LIVE(kMenuFontSize, Style::fontSizeBody);
  TOKENS_LIVE(kShortcutFontSize, Style::fontSizeCaption);
  // Rulebook 9.9: check mark and submenu chevron 12; the check sits in a 16 column, 8 before the label.
  TOKENS_LIVE(kMenuGlyphSize, Tokens::sizeSymbolInline);
  TOKENS_LIVE(kToggleSlot, Tokens::sizeSymbol + Tokens::spaceP8);

  float safeScale(float scale) noexcept { return std::max(0.1F, scale); }

  ColorSpec inkFor(ColorRole role, bool interactive) {
    return colorSpecFromRole(role, Style::enabledOpacity(interactive));
  }

  bool hasToggle(const ContextMenuControlEntry& entry) { return entry.checkmark || entry.radio; }

  bool isInteractive(const ContextMenuControlEntry& entry) {
    return entry.enabled && !entry.separator && !entry.header && entry.dots.empty();
  }
  // Mockup files-v2 .mi: a 16 symbol, then the 8 gap; rows without one keep the column empty.
  TOKENS_LIVE(kSymbolGap, Tokens::spaceP8);
  constexpr float kDotCell = 24.0F; // .qtags .tagd: 24 cells, 12 dots
  constexpr float kDot = 12.0F;
  // A destructive row is known by its red symbol, so it always has one.
  std::string_view symbolOf(const ContextMenuControlEntry& entry) {
    return entry.glyph.empty() && entry.danger ? std::string_view("circle-x") : std::string_view(entry.glyph);
  }
  bool hasSymbolColumn(const std::vector<ContextMenuControlEntry>& entries) {
    return std::ranges::any_of(entries, [](const ContextMenuControlEntry& e) {
      return !symbolOf(e).empty() || !e.iconFile.empty();
    });
  }
  float symbolSlot(float scale) { return (Tokens::sizeSymbol + kSymbolGap) * scale; }
  bool hasAppIcons(const std::vector<ContextMenuControlEntry>& entries) {
    return std::ranges::any_of(entries, [](const ContextMenuControlEntry& e) { return !e.iconFile.empty(); });
  }
  // Space before the label. A check mark shares a symbol's column, but an app icon keeps its own: a menu of
  // checkable apps reads check, icon, name.
  float leadingColumns(bool symbols, bool toggles, bool appIcons, float scale) {
    if (symbols) {
      return toggles && appIcons ? kToggleSlot * scale + symbolSlot(scale) : symbolSlot(scale);
    }
    return toggles ? kToggleSlot * scale : 0.0F;
  }
  ColorSpec itemColor(bool interactive) { return inkFor(ColorRole::Label1, interactive); }
  // Red text has no steady contrast on clear glass: only the symbol is red.
  ColorSpec symbolColor(const ContextMenuControlEntry& entry) {
    return entry.danger ? inkFor(ColorRole::DangerText, entry.enabled) : itemColor(entry.enabled);
  }
  // Rulebook 9.9: check symbol accent_text; header caption 600 label_3.
  ColorSpec checkColor(bool interactive) { return inkFor(ColorRole::AccentText, interactive); }
  ColorSpec headerColor() { return colorSpecFromRole(ColorRole::Label3); }
  // Only a set check or a filled radio is accent; an empty radio and the mixed minus keep the row's ink.
  ColorSpec toggleColor(const ContextMenuControlEntry& entry) {
    return entry.toggleState == 1 ? checkColor(entry.enabled) : itemColor(entry.enabled);
  }
  float labelSize(const ContextMenuControlEntry& entry) { return entry.header ? kHeaderFontSize : kMenuFontSize; }
  FontWeight labelWeight(const ContextMenuControlEntry& entry) {
    return entry.header ? FontWeight::SemiBold : FontWeight::Normal;
  }
  float entryHeight(const ContextMenuControlEntry& entry) {
    if (entry.separator) {
      return kSeparatorHeight;
    }
    if (entry.header) {
      return kHeaderHeight;
    }
    return entry.subtitle.empty() ? kItemHeight : kTwoLineItemHeight;
  }
  float entryIndent(const ContextMenuControlEntry& entry, float scale) {
    return static_cast<float>(entry.indentLevel) * Style::spaceMd * scale;
  }

  // Horizontal space the entry's leading indicator dot / swatch strip occupies, including its
  // trailing gap. The strip's metrics are font-derived, so this is layout-independent.
  bool hasDotColumn(const std::vector<ContextMenuControlEntry>& entries) {
    return std::ranges::any_of(entries, [](const ContextMenuControlEntry& e) { return e.indicatorColor.has_value(); });
  }
  // dotColumn: some row has a dot, so rows without one keep its space and their labels line up.
  float leadingVisualSlot(const ContextMenuControlEntry& entry, float scale, bool dotColumn) {
    if (!entry.swatchPreview.empty()) {
      ColorSwatchPreviewStrip strip;
      strip.setMetricsFromFontSize(kMenuFontSize * scale);
      strip.setPreview(entry.swatchPreview);
      return strip.preferredWidth() + Style::spaceSm * scale;
    }
    if (dotColumn && !entry.header) {
      return std::round(kMenuFontSize * scale) + Style::spaceSm * scale;
    }
    return 0.0F;
  }

  // Measures text as the row draws it (a Label), so the menu width and the row layout agree to the pixel.
  float labelWidth(Renderer& renderer, const std::string& text, float fontSize, FontWeight weight) {
    auto label = ui::label({.text = text, .fontSize = fontSize, .fontWeight = weight, .maxLines = 1});
    label->measure(renderer);
    return label->width();
  }

  std::string_view toggleGlyphName(const ContextMenuControlEntry& entry) {
    if (entry.toggleState == 2) {
      return "minus";
    }
    if (entry.radio) {
      return entry.toggleState == 1 ? "circle-dot" : "circle";
    }
    return entry.toggleState == 1 ? "check" : "";
  }

} // namespace

ContextMenuControl::ContextMenuControl() : Node(NodeType::Base) { setAccessible({.role = AccessibleRole::Menu}); }

void ContextMenuControl::setEntries(std::vector<ContextMenuControlEntry> entries) {
  m_entries = std::move(entries);
  m_highlightedIndex = kNoHighlight;
  m_needsRebuild = true;
  markLayoutDirty();
}

void ContextMenuControl::setReserveToggleSpace(bool reserve) {
  if (m_reserveToggleSpace == reserve) {
    return;
  }
  m_reserveToggleSpace = reserve;
  m_needsRebuild = true;
  markLayoutDirty();
}

void ContextMenuControl::setMaxVisible(std::size_t maxVisible) {
  m_maxVisible = std::max<std::size_t>(1, maxVisible);
  m_needsRebuild = true;
  markLayoutDirty();
}

void ContextMenuControl::setMenuWidth(float width) {
  m_menuWidth = std::max(1.0F, width);
  m_needsRebuild = true;
  markLayoutDirty();
}

void ContextMenuControl::setContentScale(float scale) {
  const float clamped = safeScale(scale);
  if (m_contentScale == clamped) {
    return;
  }
  m_contentScale = clamped;
  m_needsRebuild = true;
  markLayoutDirty();
}

void ContextMenuControl::setSubmenuDirection(ContextSubmenuDirection direction) {
  m_submenuDirection = direction;
  m_needsRebuild = true;
  markLayoutDirty();
}

void ContextMenuControl::setOnActivate(std::function<void(const ContextMenuControlEntry&)> onActivate) {
  m_onActivate = std::move(onActivate);
}

void ContextMenuControl::setOnSubmenuOpen(
    std::function<void(const ContextMenuControlEntry&, float rowCenterY)> onSubmenuOpen
) {
  m_onSubmenuOpen = std::move(onSubmenuOpen);
}

void ContextMenuControl::setRedrawCallback(std::function<void()> redrawCallback) {
  m_redrawCallback = std::move(redrawCallback);
}

void ContextMenuControl::applyHighlightVisuals() {
  for (std::size_t i = 0; i < m_rows.size(); ++i) {
    if (m_rows[i].apply) {
      m_rows[i].apply(i == m_highlightedIndex && m_rows[i].interactive);
    }
  }
  if (m_highlightedIndex < m_rows.size() && m_rows[m_highlightedIndex].interactive) {
    const RowVisual& row = m_rows[m_highlightedIndex];
    m_lens.moveTo(row.y, row.y + row.height, m_lensX, m_lensWidth, m_lensRadius, true);
  } else {
    m_lens.hide();
  }
}

void ContextMenuControl::setHighlightedIndex(std::size_t index) {
  if (index >= m_entries.size()) {
    m_highlightedIndex = kNoHighlight;
    applyHighlightVisuals();
    return;
  }
  m_highlightedIndex = index;
  if (m_highlightedIndex < m_rows.size() && !m_rows[m_highlightedIndex].interactive) {
    if (!moveHighlight(1) && !moveHighlight(-1)) {
      applyHighlightVisuals();
    }
    return;
  }
  applyHighlightVisuals();
  if (m_redrawCallback) {
    m_redrawCallback();
  }
}

bool ContextMenuControl::moveHighlight(int delta) {
  if (m_rows.empty() || delta == 0) {
    return false;
  }
  const std::size_t count = m_rows.size();
  std::size_t idx = m_highlightedIndex < count ? m_highlightedIndex : (delta > 0 ? count - 1 : 0);
  for (std::size_t step = 0; step < count; ++step) {
    if (delta > 0) {
      idx = (idx + 1) % count;
    } else {
      idx = (idx + count - 1) % count;
    }
    if (m_rows[idx].interactive) {
      m_highlightedIndex = idx;
      applyHighlightVisuals();
      if (m_redrawCallback) {
        m_redrawCallback();
      }
      return true;
    }
  }
  return false;
}

bool ContextMenuControl::activateHighlighted() {
  if (m_highlightedIndex >= m_entries.size() || m_highlightedIndex >= m_rows.size()) {
    return false;
  }
  const ContextMenuControlEntry& entry = m_entries[m_highlightedIndex];
  if (!isInteractive(entry)) {
    return false;
  }
  if (entry.hasSubmenu) {
    if (m_onSubmenuOpen) {
      const float centerY = m_rows[m_highlightedIndex].y + m_rows[m_highlightedIndex].height * 0.5F;
      m_onSubmenuOpen(entry, centerY);
    }
    return true;
  }
  if (m_onActivate) {
    m_onActivate(entry);
  }
  return true;
}

float ContextMenuControl::rowTop(std::size_t index) const noexcept {
  return index < m_rows.size() ? m_rows[index].y : 0.0F;
}

float ContextMenuControl::rowBottom(std::size_t index) const noexcept {
  if (index >= m_rows.size()) {
    return 0.0F;
  }
  return m_rows[index].y + m_rows[index].height;
}

float ContextMenuControl::preferredHeight() const { return preferredHeight(m_entries, m_maxVisible, m_contentScale); }

float ContextMenuControl::preferredWidth(
    Renderer& renderer, const std::vector<ContextMenuControlEntry>& entries, float scale, bool reserveToggleSpace
) {
  scale = safeScale(scale);
  float maxRowWidth = 0.0F;
  const bool symbols = hasSymbolColumn(entries);
  const bool dots = hasDotColumn(entries);
  reserveToggleSpace = reserveToggleSpace || std::ranges::any_of(entries, hasToggle);
  const float toggleSlot = leadingColumns(symbols, reserveToggleSpace, hasAppIcons(entries), scale);
  for (const ContextMenuControlEntry& entry : entries) {
    if (!entry.dots.empty()) {
      maxRowWidth = std::max(maxRowWidth, static_cast<float>(entry.dots.size()) * kDotCell * scale);
      continue;
    }
    if (entry.separator || entry.label.empty()) {
      continue;
    }
    const float textWidth = std::ceil(std::max(
        labelWidth(renderer, entry.label, labelSize(entry) * scale, labelWeight(entry)),
        entry.subtitle.empty() ? 0.0F
                               : renderer.measureText(entry.subtitle, Style::fontSizeCaption * scale, {FontWeight::Normal})
                                     .width));
    // Mirrors rebuildRows: 8px label inset each side, 30px right when a chevron is drawn.
    const float sidePadding = (entry.hasSubmenu ? 30.0F : 16.0F) * scale;
    const float shortcutSlot = entry.shortcut.empty() || entry.header
        ? 0.0F
        : labelWidth(renderer, entry.shortcut, kShortcutFontSize * scale, FontWeight::Normal) + Style::spaceLg * scale;
    maxRowWidth = std::max(
        maxRowWidth,
        textWidth + entryIndent(entry, scale) + toggleSlot + leadingVisualSlot(entry, scale, dots) + shortcutSlot
            + sidePadding
    );
  }
  return maxRowWidth + kMenuPadding * scale * 2.0F;
}

float ContextMenuControl::preferredHeight(
    const std::vector<ContextMenuControlEntry>& entries, std::size_t maxVisible, float scale
) {
  scale = safeScale(scale);
  const std::size_t visibleEntries = std::min(entries.size(), std::max<std::size_t>(1, maxVisible));
  if (visibleEntries == 0) {
    return kMenuPadding * scale * 2.0F;
  }

  float contentHeight = 0.0F;
  for (std::size_t i = 0; i < visibleEntries; ++i) {
    contentHeight += entryHeight(entries[i]) * scale;
  }
  return kMenuPadding * scale * 2.0F + contentHeight + kItemGap * scale * static_cast<float>(visibleEntries - 1);
}

void ContextMenuControl::doLayout(Renderer& renderer) {
  if (m_needsRebuild) {
    rebuild(renderer);
  }
  Node::doLayout(renderer);
}

void ContextMenuControl::rebuild(Renderer& renderer) {
  uiAssertNotRendering("ContextMenuControl::rebuild");
  m_lens.hide();
  while (!children().empty()) {
    removeChild(children().back().get());
  }

  setSize(m_menuWidth, preferredHeight());

  // No background here: the control is scrolled content, so the rounded popup card is drawn by
  // the host at the fixed viewport rect (popup_chrome::addCardBackground) — otherwise the card's
  // corners scroll away with the rows.
  rebuildRows(renderer);
  m_needsRebuild = false;
}

void ContextMenuControl::rebuildRows(Renderer& renderer) {
  const float scale = m_contentScale;
  const float menuPadding = kMenuPadding * scale;
  const float itemGap = kItemGap * scale;
  const std::size_t visibleItems = std::min(m_entries.size(), m_maxVisible);
  const float rowWidth = width() - menuPadding * 2.0F;
  // Concentric with the container: the highlight is inset by menuPadding, so its
  // radius tracks the container radius minus that inset at any corner roundness.
  const float highlightRadius = std::max(0.0F, Style::scaledMenuRadius(scale) - menuPadding);
  float currentY = menuPadding;
  m_rows.clear();
  m_lens = LensTrack{};
  m_lens.attach(*this, animationManager(), true, scale);
  m_lens.setZIndex(-1);
  m_lensX = menuPadding;
  m_lensWidth = rowWidth;
  m_lensRadius = highlightRadius;
  m_rows.reserve(visibleItems);
  const bool symbols = hasSymbolColumn(m_entries);
  const bool dots = hasDotColumn(m_entries);
  // One toggle in the menu gives every row its slot, so the labels share one edge.
  const bool toggles = m_reserveToggleSpace || std::ranges::any_of(m_entries, hasToggle);
  const bool appIcons = hasAppIcons(m_entries);
  // A check mark gets its own column before the app icons (see leadingColumns).
  const float checkColumn = symbols && toggles && appIcons ? kToggleSlot * scale : 0.0F;

  for (std::size_t i = 0; i < visibleItems; ++i) {
    const ContextMenuControlEntry& entry = m_entries[i];
    const bool interactive = isInteractive(entry);
    const bool separator = entry.separator;
    const float rowHeight = entryHeight(entry) * scale;

    auto row = std::make_unique<InputArea>();
    row->setFrameSize(rowWidth, rowHeight);
    row->setPosition(menuPadding, currentY);
    row->setEnabled(interactive);
    if (separator) {
      row->setAccessible({.role = AccessibleRole::Separator});
    } else {
      row->setAccessible({
          .role = entry.header ? AccessibleRole::Label : AccessibleRole::MenuItem,
          .name = entry.label,
          .checked = entry.checkmark || entry.radio || entry.toggleState >= 0
              ? std::optional<bool>(entry.toggleState == 1)
              : std::nullopt,
          .expandable = entry.hasSubmenu,
          .disabled = !interactive,
          .actionName = entry.header ? "" : "click",
      });
    }

    Box* rowBgPtr = nullptr;
    Label* labelPtr = nullptr;
    Glyph* togglePtr = nullptr;
    Glyph* chevronPtr = nullptr;

    const float rowCenterY = currentY + rowHeight * 0.5F;
    row->setOnClick([this, entry, rowCenterY](const InputArea::PointerData& data) {
      if (!isInteractive(entry) || data.button != BTN_LEFT) {
        return;
      }
      if (entry.hasSubmenu) {
        if (m_onSubmenuOpen) {
          m_onSubmenuOpen(entry, rowCenterY);
        }
      } else {
        if (m_onActivate) {
          m_onActivate(entry);
        }
      }
    });

    if (!entry.dots.empty()) {
      for (std::size_t d = 0; d < entry.dots.size(); ++d) {
        auto cell = std::make_unique<InputArea>();
        cell->setFrameSize(kDotCell * scale, rowHeight);
        cell->setPosition(static_cast<float>(d) * kDotCell * scale, 0.0F);
        if (entry.dots[d].selected) {
          const float side = (kDot + 6.0F) * scale;
          auto ring = std::make_unique<Box>();
          ring->setBorder(colorSpecFromRole(ColorRole::Label1), 1.5F * scale);
          ring->setFrameSize(side, side);
          ring->setRadius(side * 0.5F);
          ring->setPosition((kDotCell * scale - side) * 0.5F, std::round((rowHeight - side) * 0.5F));
          cell->addChild(std::move(ring));
        }
        auto dot = std::make_unique<Box>();
        dot->setFill(entry.dots[d].color);
        dot->setBorder(colorSpecFromRole(ColorRole::Label1, 0.25F), 1.0F * scale); // black shows on a dark menu
        dot->setFrameSize(kDot * scale, kDot * scale);
        dot->setRadius(kDot * scale * 0.5F);
        dot->setPosition((kDotCell - kDot) * 0.5F * scale, std::round((rowHeight - kDot * scale) * 0.5F));
        cell->addChild(std::move(dot));
        cell->setOnClick([this, entry, id = entry.dots[d].id](const InputArea::PointerData& data) {
          if (data.button != BTN_LEFT || !m_onActivate) {
            return;
          }
          ContextMenuControlEntry picked = entry;
          picked.id = id;
          m_onActivate(picked);
        });
        row->addChild(std::move(cell));
      }
    } else if (!entry.separator) {
      row->addChild(
          ui::box({
              .out = &rowBgPtr,
              .fill = clearColorSpec(),
              .radius = highlightRadius,
              .width = rowWidth,
              .height = rowHeight,
          })
      );

      const float toggleSlot = leadingColumns(symbols, toggles, appIcons, scale);
      const float indent = entryIndent(entry, scale);
      const std::string_view toggleGlyph = toggleGlyphName(entry);
      if (checkColumn > 0.0F && !toggleGlyph.empty()) {
        auto check = ui::glyph({
            .glyph = std::string(toggleGlyph),
            .glyphSize = kMenuGlyphSize * scale,
            .color = toggleColor(entry),
        });
        check->measure(renderer);
        check->setPosition(std::round(8.0F * scale + indent + (Tokens::sizeSymbol * scale - check->width()) * 0.5F),
                           (rowHeight - check->height()) * 0.5F);
        row->addChild(std::move(check));
      }
      const std::string_view symbol = symbolOf(entry);
      const std::string leadingGlyph(
          !symbol.empty() ? symbol : checkColumn > 0.0F ? std::string_view() : std::string_view(toggleGlyph)
      );
      if (!entry.iconFile.empty()) {
        const float size = Tokens::sizeSymbol * scale;
        auto icon = std::make_unique<AppIconNode>(entry.iconFile, size);
        icon->setPosition(std::round(8.0F * scale + indent + checkColumn), std::round((rowHeight - size) * 0.5F));
        row->addChild(std::move(icon));
      } else if (!leadingGlyph.empty()) {
        // In the symbol column a check mark centres on the 16 cell.
        const float size = !symbol.empty() ? Tokens::sizeSymbol * scale : kMenuGlyphSize * scale;
        // A symbol follows the row's ink when highlighted; a check stays accent, a destructive symbol red.
        auto glyph = ui::glyph({
            .out = symbol.empty() || entry.danger ? nullptr : &togglePtr,
            .glyph = leadingGlyph,
            .glyphSize = size,
            .color = symbol.empty() ? toggleColor(entry) : symbolColor(entry),
        });
        glyph->measure(renderer);
        const float x = 8.0F * scale + indent + (Tokens::sizeSymbol * scale - glyph->width()) * 0.5F;
        glyph->setPosition(std::round(x), (rowHeight - glyph->height()) * 0.5F);
        row->addChild(std::move(glyph));
      }

      float shortcutSlot = 0.0F;
      if (!entry.shortcut.empty() && !entry.header) {
        auto shortcut = ui::label({
            .text = entry.shortcut,
            .fontSize = kShortcutFontSize * scale,
            .color = colorSpecFromRole(ColorRole::Label3),
            .maxWidth = std::round(rowWidth * 0.5F),
            .maxLines = 1,
            .ellipsize = TextEllipsize::End,
        });
        shortcut->measure(renderer);
        const float trailing = (entry.hasSubmenu ? 30.0F : 8.0F) * scale;
        shortcut->setPosition(
            std::round(rowWidth - trailing - shortcut->width()), (rowHeight - shortcut->height()) * 0.5F
        );
        shortcutSlot = shortcut->width() + Style::spaceLg * scale;
        row->addChild(std::move(shortcut));
      }

      const float leadingSlot = leadingVisualSlot(entry, scale, dots);
      if (!entry.swatchPreview.empty()) {
        auto strip = std::make_unique<ColorSwatchPreviewStrip>();
        strip->setMetricsFromFontSize(kMenuFontSize * scale);
        strip->setPreview(entry.swatchPreview);
        strip->setPosition(
            8.0F * scale + indent + toggleSlot, std::round((rowHeight - strip->preferredHeight()) * 0.5F)
        );
        row->addChild(std::move(strip));
      } else if (entry.indicatorColor.has_value()) {
        const float dotSize = std::round(kMenuFontSize * scale);
        auto dot = std::make_unique<Box>();
        dot->setFill(*entry.indicatorColor);
        dot->setBorder(colorSpecFromRole(ColorRole::Stroke), 1.5F);
        dot->setFrameSize(dotSize, dotSize);
        dot->setRadius(dotSize * 0.5F);
        dot->setPosition(8.0F * scale + indent + toggleSlot, std::round((rowHeight - dotSize) * 0.5F));
        row->addChild(std::move(dot));
      }

      auto label = ui::label({
          .out = &labelPtr,
          .text = entry.label,
          .fontSize = labelSize(entry) * scale,
          .fontWeight = labelWeight(entry),
          .color = entry.header ? headerColor() : itemColor(entry.enabled),
          .maxWidth = entry.hasSubmenu ? (rowWidth - 30.0F * scale - indent - toggleSlot - leadingSlot - shortcutSlot)
                                       : (rowWidth - 16.0F * scale - indent - toggleSlot - leadingSlot - shortcutSlot),
          .maxLines = 1,
          .ellipsize = entry.ellipsize,
      });
      label->measure(renderer);
      const float textX = 8.0F * scale + indent + toggleSlot + leadingSlot;
      if (entry.subtitle.empty()) {
        label->setPosition(textX, (rowHeight - label->height()) * 0.5F);
      } else {
        auto sub = ui::label({
            .text = entry.subtitle,
            .fontSize = Style::fontSizeCaption * scale,
            .color = colorSpecFromRole(ColorRole::Label2),
            .maxWidth = label->maxWidth(),
            .maxLines = 1,
            .ellipsize = TextEllipsize::End,
        });
        sub->measure(renderer);
        const float top = std::round((rowHeight - label->height() - sub->height()) * 0.5F);
        label->setPosition(textX, top);
        sub->setPosition(textX, top + label->height());
        row->addChild(std::move(sub));
      }
      row->addChild(std::move(label));

      if (entry.hasSubmenu) {
        auto chevron = ui::glyph({
            .out = &chevronPtr,
            .glyph = m_submenuDirection == ContextSubmenuDirection::Right ? "chevron-right" : "chevron-left",
            .glyphSize = kMenuGlyphSize * scale,
            .color = inkFor(ColorRole::Label3, entry.enabled),
        });
        chevron->measure(renderer);
        chevron->setPosition(rowWidth - 8.0F * scale - chevron->width(), (rowHeight - chevron->height()) * 0.5F);
        row->addChild(std::move(chevron));
      }
    } else {
      row->addChild(
          ui::box({
              .out = &rowBgPtr,
              .fill = clearColorSpec(),
              .radius = highlightRadius,
              .width = rowWidth,
              .height = rowHeight,
          })
      );

      row->addChild(
          ui::label({
              .out = &labelPtr,
              .text = "",
              .fontSize = kMenuFontSize * scale,
              .color = colorSpecFromRole(ColorRole::Label2),
          })
      );

      const float separatorThickness = std::max(1.0F, scale);

      row->addChild(
          ui::separator({
              .orientation = SeparatorOrientation::HorizontalRule,
              .width = rowWidth,
              .height = separatorThickness,
              .configure = [rowHeight, separatorThickness](Separator& sep) {
                sep.setThickness(separatorThickness);
                sep.setPosition(0.0F, (rowHeight - separatorThickness) * 0.5F);
              },
          })
      );
    }

    RowVisual visual{
        .y = currentY,
        .height = rowHeight,
        .interactive = interactive,
    };
    if (rowBgPtr != nullptr && labelPtr != nullptr) {
      visual.apply = [labelPtr, togglePtr, chevronPtr, interactive, separator, header = entry.header,
                      ink = itemColor(interactive)](bool /*highlighted*/) {
        if (header) {
          labelPtr->setColor(headerColor());
        } else if (separator) {
          labelPtr->setColor(colorSpecFromRole(ColorRole::Label2));
        } else {
          labelPtr->setColor(ink);
        }
        if (togglePtr != nullptr) {
          togglePtr->setColor(ink);
        }
        if (chevronPtr != nullptr) {
          chevronPtr->setColor(inkFor(ColorRole::Label3, interactive));
        }
      };

      row->setOnEnter([this, i](const InputArea::PointerData& /*data*/) { setHighlightedIndex(i); });
      row->setOnLeave([this] {
        applyHighlightVisuals();
        if (m_redrawCallback) {
          m_redrawCallback();
        }
      });
      row->setOnPress([this, i, interactive](const InputArea::PointerData& /*data*/) {
        if (!interactive) {
          return;
        }
        setHighlightedIndex(i);
      });
    }
    m_rows.push_back(std::move(visual));

    addChild(std::move(row));
    currentY += rowHeight + itemGap;
  }

  if (m_highlightedIndex >= m_rows.size()) {
    m_highlightedIndex = kNoHighlight;
  }
  applyHighlightVisuals();
}
