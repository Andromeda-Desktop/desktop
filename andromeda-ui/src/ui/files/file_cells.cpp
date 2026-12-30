#include "ui/files/file_cells.h"

#include "core/files/file_info.h"
#include "render/core/mat3.h"
#include "render/core/renderer.h"
#include "render/scene/accessible.h"
#include "tokens/files.h"
#include "tokens/grid.h"
#include "tokens/list.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/flex.h"
#include "ui/controls/glyph.h"
#include "ui/controls/label.h"
#include "ui/files/file_format.h"
#include "ui/files/file_icon.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <vector>

#include <glib.h>

namespace {
  // Radius set B (user, 2026-11-08): cards and cells 8.
  const float& kCellRadius = Tokens::radiusR8;
  const float& kIcon = Tokens::componentGridIcon;
  const float& kNameGap = Tokens::spaceP4;
  const float& kPillPadH = Tokens::spaceP4;
  const float& kPlateW = Tokens::componentFilesIconPlateWidth;
  const float& kPlateH = Tokens::componentFilesIconPlateHeight;
  const float& kPlateTop = Tokens::componentFilesIconPlateTop;
  const float& kLabelW = Tokens::componentFilesLabelWidth;
  const float& kRowInset = Tokens::componentFilesRowInset;
  const float& kColumnRowInset = Tokens::componentListCardPadding;
  const float& kRowPad = Tokens::spaceP8;
  const float& kNameMin = Tokens::componentFilesNameMin;
  const float& kDateWidth = Tokens::componentFilesColumnDate;
  const float& kSizeWidth = Tokens::componentFilesColumnSize;
  const float& kKindWidth = Tokens::componentFilesColumnKind;
  const float& kKindPad = Tokens::componentFilesColumnKindPad;
  const float& kDimensionsWidth = Tokens::componentFilesColumnDimensions;
  const float& kDurationWidth = Tokens::componentFilesColumnDuration;
  const float& kArtistWidth = Tokens::componentFilesColumnArtist;


  // Byte range in `name` of the first hit of `query`, both compared case-folded per character.
  std::optional<std::pair<std::size_t, std::size_t>> matchRange(const std::string& name, const std::string& query) {
    if (query.empty() || !g_utf8_validate(name.data(), static_cast<gssize>(name.size()), nullptr)) {
      return std::nullopt;
    }
    gchar* fq = g_utf8_casefold(query.data(), static_cast<gssize>(query.size()));
    const std::string q = fq != nullptr ? fq : "";
    g_free(fq);
    std::string folded;
    std::vector<std::size_t> origin; // folded byte -> start byte of its character in `name`
    for (const char* p = name.c_str(); *p != '\0';) {
      const char* next = g_utf8_next_char(p);
      gchar* f = g_utf8_casefold(p, next - p);
      for (const char* c = f; *c != '\0'; ++c) {
        folded.push_back(*c);
        origin.push_back(static_cast<std::size_t>(p - name.c_str()));
      }
      g_free(f);
      p = next;
    }
    const std::size_t at = q.empty() ? std::string::npos : folded.find(q);
    if (at == std::string::npos) {
      return std::nullopt;
    }
    std::size_t end = at + q.size();
    while (end < origin.size() && origin[end] == origin[end - 1]) {
      ++end;
    }
    return std::pair{origin[at], end < origin.size() ? origin[end] : name.size()};
  }

  std::string escaped(std::string_view text) {
    gchar* e = g_markup_escape_text(text.data(), static_cast<gssize>(text.size()));
    std::string out = e;
    g_free(e);
    return out;
  }

  float itemOpacity(const FileCellState& state) { return state.disabled ? 0.38F : state.ghost ? 0.56F : 1.0F; }

  float iconOf(const FileCellState& state) { return state.iconSize > 0.0F ? state.iconSize : kIcon; }

  void describe(Node& cell, const FileInfo& info, const FileCellState& state) {
    Accessible& a = cell.accessibleState();
    a.role = AccessibleRole::ListItem;
    a.name = info.displayName();
    a.selected = state.selected;
    a.disabled = state.disabled;
  }
} // namespace

ListLinePlaces drawnPlaces(const ListLine& line) {
  const bool rtl = Style::rtl();
  const Node& name = *line.name;
  ListLinePlaces out;
  if (name.clipChildren()) {
    const DamageRect clip = name.clipBounds(Mat3::identity());
    out.name = clip.x1 - clip.x0;
  } else {
    out.name = name.width();
  }
  for (std::size_t i = 0; i < kListColumns; ++i) {
    const Node* column = line.columns[i];
    if (column == nullptr || !column->visible()) {
      continue;
    }
    const float x = column->x() + column->translationX();
    out.lead[i] = rtl ? name.x() + name.width() - x - column->width() : x - name.x();
    out.width[i] = column->width();
    out.opacity[i] = column->opacity();
  }
  return out;
}

void layoutLeavingColumns(Renderer& renderer, const ListLine& line, const ListLinePlaces& from) {
  const Node& name = *line.name;
  for (std::size_t i = 0; i < kListColumns; ++i) {
    Node* column = line.columns[i];
    if (column == nullptr || column->participatesInLayout() || from.width[i] <= 0.0F) {
      continue;
    }
    column->setVisible(true);
    const float height = column->measure(renderer, LayoutConstraints::available(from.width[i], name.height())).height;
    column->arrange(renderer, LayoutRect{
        .x = Style::rtl() ? name.x() + name.width() - from.lead[i] - from.width[i] : name.x() + from.lead[i],
        .y = name.y() + std::round((name.height() - height) / 2.0F),
        .width = from.width[i],
        .height = height,
    });
  }
}

void slideColumns(const ListLine& line, const ListLinePlaces& from, float left) {
  const bool rtl = Style::rtl();
  const float old = std::clamp(left, 0.0F, 1.0F);
  Node& name = *line.name;
  if (name.clipChildren()) {
    const float in = std::min(0.0F, (from.name - name.width()) * left);
    name.setClipOutset(rtl ? in : 0.0F, rtl ? 0.0F : in, 0.0F);
  }
  for (std::size_t i = 0; i < kListColumns; ++i) {
    Node* column = line.columns[i];
    if (column == nullptr) {
      continue;
    }
    if (!column->participatesInLayout()) {
      const float shown = from.width[i] > 0.0F ? from.opacity[i] * old : 0.0F;
      column->setTranslation(0.0F, 0.0F);
      column->setVisible(shown > 0.0F);
      column->setOpacity(shown > 0.0F ? shown : 1.0F);
      continue;
    }
    if (from.width[i] <= 0.0F) {
      column->setTranslation(0.0F, 0.0F);
      column->setOpacity(1.0F - old);
      continue;
    }
    const float lead = rtl ? name.x() + name.width() - column->x() - column->width() : column->x() - name.x();
    const float away = (from.lead[i] - lead) * left;
    column->setTranslation(rtl ? -away : away, 0.0F);
    column->setOpacity(1.0F + (from.opacity[i] - 1.0F) * old);
  }
}

bool FileCellShown::matches(
    const std::shared_ptr<const FileInfo>& row, const FileCellState& now, float tileWidth, float tileHeight
) const {
  return info != nullptr && width == tileWidth && height == tileHeight && light == isResolvedLightTheme()
      && (info == row || *info == *row) && state == now;
}

void FileCellShown::set(std::shared_ptr<const FileInfo> row, FileCellState now, float tileWidth, float tileHeight) {
  info = std::move(row);
  state = std::move(now);
  width = tileWidth;
  height = tileHeight;
  light = isResolvedLightTheme();
}

std::uint64_t fileRowKey(const std::filesystem::path& location, const FileInfo& row) {
  std::uint64_t hash = 0xcbf29ce484222325ULL; // FNV-1a, so the location and the name hash as one path
  const auto add = [&hash](std::string_view text) {
    for (const char c : text) {
      hash = (hash ^ static_cast<unsigned char>(c)) * 0x100000001b3ULL;
    }
  };
  if (!row.name.starts_with('/')) {
    add(location.native());
    if (!location.native().ends_with('/')) {
      add("/");
    }
  }
  add(row.name);
  return hash != 0 ? hash : 1;
}

std::vector<std::optional<std::size_t>> findFileRows(
    const std::vector<std::shared_ptr<const FileInfo>>& rows, const std::filesystem::path& location,
    std::span<const std::uint64_t> keys
) {
  std::vector<std::optional<std::size_t>> out(keys.size());
  std::unordered_map<std::uint64_t, std::size_t> wanted;
  for (std::size_t i = 0; i < keys.size(); ++i) {
    wanted.emplace(keys[i], i);
  }
  for (std::size_t i = 0; i < rows.size() && !wanted.empty(); ++i) {
    if (const auto it = wanted.find(fileRowKey(location, *rows[i])); it != wanted.end()) {
      out[it->second] = i;
      wanted.erase(it);
    }
  }
  return out;
}

std::string shownFileName(const FileInfo& info, bool hideExtension) {
  if (!hideExtension || info.isDir) {
    return info.displayName();
  }
  const auto dot = info.displayName().rfind('.');
  return dot == std::string::npos || dot == 0 ? info.displayName() : info.displayName().substr(0, dot);
}

float FileIconCell::cellWidth(float iconSize, float scale) {
  return ((iconSize > 0.0F ? iconSize : kIcon) + Tokens::componentGridCellWidth - kIcon) * scale;
}

float FileIconCell::cellHeight(float iconSize, float scale) {
  return ((iconSize > 0.0F ? iconSize : kIcon) + Tokens::componentGridCellHeight - kIcon) * scale;
}

FileIconCell::FileIconCell(float scale) : m_scale(scale), m_iconSize(kIcon) {
  m_ring = static_cast<Box*>(addChild(ui::box({.radius = Style::scaledRadius(kCellRadius + Style::focusRingWidth, scale)})));
  m_plate = static_cast<Box*>(addChild(ui::box({.radius = Style::scaledRadius(kCellRadius, scale)})));
  m_mark = static_cast<Box*>(addChild(ui::box({.radius = Tokens::spaceP2 * scale, .width = Tokens::spaceP4 * scale,
                                                .height = Tokens::spaceP20 * scale, .visible = false})));
  m_icon = static_cast<FileIcon*>(addChild(std::make_unique<FileIcon>(kIcon * scale)));
  m_namePill = static_cast<Box*>(addChild(ui::box({.radius = Style::scaledRadius(Tokens::radiusR4, scale)})));
  m_name = static_cast<Label*>(addChild(ui::label({
      .fontSize = Style::fontSizeCaption * scale,
      .fontWeight = FontWeight::Medium,
      .maxLines = 2,
      .textAlign = TextAlign::Center,
      .ellipsize = TextEllipsize::Middle,
  })));
  m_name->setUseMarkup(true);
}

void FileIconCell::bind(Renderer& renderer, const FileInfo& info, float width, float height, FileCellState state) {
  describe(*this, info, state);
  const float s = m_scale;
  setSize(width, height);
  setOpacity(itemOpacity(state));
  setTransformOrigin(width / 2.0F, height / 2.0F);

  const float iconSize = iconOf(state);
  const float plateW = std::round((iconSize + kPlateW - kIcon) * s);
  const float plateH = std::round((iconSize + kPlateH - kIcon) * s);
  const float plateX = std::round((width - plateW) / 2.0F);
  const float plateY = std::round(kPlateTop * s);
  m_plate->setPosition(plateX, plateY);
  m_plate->setSize(plateW, plateH);
  m_plate->setFill(state.dropTarget ? selectionTint()
                   : state.selected || state.pressed ? colorSpecFromRole(ColorRole::Fill2)
                   : state.hovered ? colorSpecFromRole(ColorRole::Fill1)
                                   : clearColorSpec());

  // The compare mark sits at the cell's left edge, centred on the plate.
  m_mark->setVisible(state.mark.has_value());
  if (state.mark) {
    m_mark->setFill(*state.mark);
    m_mark->setPosition(0.0F, std::round(plateY + (plateH - Tokens::spaceP20 * s) / 2.0F));
    m_mark->setSize(Tokens::spaceP4 * s, Tokens::spaceP20 * s);
  }

  if (std::abs(m_iconSize - iconSize) > 0.5F) {
    (void)removeChild(m_icon);
    m_icon = static_cast<FileIcon*>(addChild(std::make_unique<FileIcon>(iconSize * s)));
    m_iconSize = iconSize;
  }
  m_icon->bind(renderer, info, state.path, state.thumbnails, state.duration);
  m_icon->setPosition(std::round(plateX + (plateW - m_icon->width()) / 2.0F),
                      std::round(plateY + (plateH - m_icon->height()) / 2.0F));

  const float nameTop = plateY + plateH + kNameGap * s;
  m_name->setText(fileNameWrapMarkup(shownFileName(info, state.hideExtension), !info.isDir && !state.hideExtension));
  m_name->setMaxWidth(std::min(width, (iconSize + kLabelW - kIcon) * s) - 2.0F * kPillPadH * s);
  m_name->setColor(colorSpecFromRole(ColorRole::Label1));
  m_name->layout(renderer);
  const float nameW = m_name->width();
  m_name->setPosition(std::round((width - nameW) / 2.0F), nameTop);
  m_namePill->setPosition(std::round((width - nameW) / 2.0F - kPillPadH * s), nameTop);
  m_namePill->setSize(nameW + (kPillPadH + kPillPadH) * s, m_name->height());
  m_namePill->setFill(!state.selected  ? clearColorSpec()
                      : state.inactive ? colorSpecFromRole(ColorRole::Fill2)
                                       : selectionTint());

  // Focus ring: 2 px, 2 px outside the plate, only after a key (state.cursor).
  const float ring = Style::focusRingWidth * s;
  m_ring->setPosition(plateX - ring - ring, plateY - ring - ring);
  m_ring->setSize(plateW + ring * 4.0F, plateH + ring * 4.0F);
  m_ring->setFill(clearColorSpec());
  if (state.dropTarget) {
    m_ring->setBorder(colorSpecFromRole(ColorRole::Accent), ring);
  } else if (state.cursor) {
    m_ring->setBorder(focusRingColorSpec(), ring);
  } else {
    m_ring->setBorder(clearColorSpec(), 0.0F);
  }
}

Node* FileIconCell::nameNode() const noexcept { return m_name; }

Node* FileListRow::nameNode() const noexcept { return m_name; }

float FileListRow::textInset(float scale) { return (kRowInset + kRowPad) * scale; }

std::pair<float, float> FileListRow::disclosureSpan(int depth, float scale) {
  const float x = textInset(scale) + static_cast<float>(depth) * Tokens::spaceP16 * scale;
  return {x - Tokens::spaceP4 * scale, x + (Tokens::sizeSymbolInline + Tokens::spaceP4) * scale};
}

float FileListRow::Columns::at(std::uint8_t column) const noexcept {
  switch (column) {
  case ListColumnLayout::Date: return date;
  case ListColumnLayout::Size: return size;
  case ListColumnLayout::Kind: return kind;
  case ListColumnLayout::Dimensions: return dimensions;
  case ListColumnLayout::Duration: return duration;
  case ListColumnLayout::Artist: return artist;
  default: return 0.0F;
  }
}

float FileListRow::nameMin(float scale) { return kNameMin * scale; }

float FileListRow::leadPad(std::uint8_t column, const Columns& columns, const ListColumnLayout* layout, float scale) {
  if (column == ListColumnLayout::Kind || column == ListColumnLayout::Artist) {
    return kKindPad * scale;
  }
  static constexpr ListColumnLayout kOwn;
  std::optional<std::uint8_t> before;
  for (const std::uint8_t other : (layout != nullptr ? layout : &kOwn)->order) {
    if (other == column) {
      break;
    }
    before = columns.at(other) > 0.0F ? std::optional(other) : before;
  }
  const bool startsLeft = column == ListColumnLayout::Date || column == ListColumnLayout::Dimensions;
  return startsLeft && (before == ListColumnLayout::Size || before == ListColumnLayout::Duration) ? kKindPad * scale : 0.0F;
}

FileListRow::Columns FileListRow::columnsFor(float width, float scale, bool where, std::uint8_t extra,
                                             const ListColumnLayout* layout) {
  const auto wide = [&](ListColumnLayout::Column column, float own) {
    return (layout != nullptr && layout->width[column] > 0.0F ? layout->width[column] : own) * scale;
  };
  // Row insets and paddings, then Name >= 120; drop the optional columns (last first), then Kind, then Date.
  const float fixed = 2.0F * textInset(scale);
  if (!where && extra != 0) {
    Columns c = columnsFor(1.0e6F, scale, false, 0, layout);
    const auto fits = [&] { return fixed + kNameMin * scale + c.date + c.size + c.kind + c.dimensions + c.duration + c.artist <= width; };
    c.dimensions = (extra & file_columns::kDimensions) != 0 ? wide(ListColumnLayout::Dimensions, kDimensionsWidth) : 0.0F;
    c.duration = (extra & file_columns::kDuration) != 0 ? wide(ListColumnLayout::Duration, kDurationWidth) : 0.0F;
    c.artist = (extra & file_columns::kArtist) != 0 ? wide(ListColumnLayout::Artist, kArtistWidth) : 0.0F;
    for (float* drop : {&c.artist, &c.duration, &c.dimensions, &c.kind, &c.date}) {
      if (fits()) {
        break;
      }
      *drop = 0.0F;
    }
    return c;
  }
  if (where) {
    Columns c{.date = kDateWidth * scale, .where = Tokens::componentFilesColumnWhere * scale};
    if (fixed + kNameMin * scale + c.date + c.where > width) {
      c.date = 0.0F;
    }
    return c;
  }
  Columns c{.date = wide(ListColumnLayout::Date, kDateWidth), .size = wide(ListColumnLayout::Size, kSizeWidth),
            .kind = wide(ListColumnLayout::Kind, kKindWidth)};
  const auto used = [&] { return fixed + kNameMin * scale + c.date + c.size + c.kind; };
  if (used() > width) {
    c.kind = 0.0F;
  }
  if (used() > width) {
    c.date = 0.0F;
  }
  if (used() > width) {
    c.size = std::min(c.size, kSizeWidth * scale);
  }
  return c;
}

FileListRow::FileListRow(float scale) : m_scale(scale) {
  m_background = static_cast<Box*>(addChild(ui::box({.radius = Style::scaledRadius(kCellRadius, scale)})));
  m_row = static_cast<Flex*>(addChild(ui::row({.align = FlexAlign::Center, .paddingH = kRowPad * scale})));
  auto name = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale,
                       .minWidth = kNameMin * scale,
                       .clipChildren = true, .flexGrow = 1.0F});
  name->setPadding(0.0F, Tokens::spaceP8 * scale, 0.0F, 0.0F);
  m_indent = static_cast<Flex*>(name->addChild(ui::row({})));
  m_disclosure = static_cast<Glyph*>(name->addChild(ui::glyph({.glyph = std::string("chevron-right"),
                                                               .glyphSize = Tokens::sizeSymbolInline * scale,
                                                               .color = colorSpecFromRole(ColorRole::Label3)})));
  m_mark = static_cast<Box*>(name->addChild(ui::box({.radius = Tokens::spaceP2 * scale, .width = Tokens::spaceP4 * scale,
                                                      .height = Tokens::spaceP20 * scale, .visible = false,
                                                      .participatesInLayout = false})));
  m_icon = static_cast<FileIcon*>(name->addChild(std::make_unique<FileIcon>(Tokens::spaceP20 * scale)));
  m_match = static_cast<Box*>(name->addChild(ui::box({.radius = Tokens::spaceP2 * scale, .visible = false,
                                                       .participatesInLayout = false})));
  m_name = static_cast<Label*>(name->addChild(ui::label({
      .fontSize = Style::fontSizeBody * scale,
      .maxLines = 1,
      .ellipsize = TextEllipsize::Middle,
      .flexGrow = 1.0F,
  })));
  m_nameBox = static_cast<Flex*>(m_row->addChild(std::move(name)));
  const auto column = [&](Flex* parent, TextAlign align, const char* features) {
    return static_cast<Label*>(parent->addChild(ui::label({
        .fontSize = Style::fontSizeBody * scale,
        .fontFeatures = std::string(features),
        .maxLines = 1,
        .textAlign = align,
        .ellipsize = TextEllipsize::End,
    })));
  };
  m_where = column(m_row, TextAlign::Start, "");
  m_dateBox = static_cast<Flex*>(m_row->addChild(ui::row({.align = FlexAlign::Center})));
  m_date = column(m_dateBox, TextAlign::Start, "");
  m_date->setFlexGrow(1.0F);
  m_size = column(m_row, TextAlign::End, "tnum");
  m_kindBox = static_cast<Flex*>(m_row->addChild(ui::row({.align = FlexAlign::Center})));
  m_kindBox->setPadding(0.0F, 0.0F, 0.0F, kKindPad * scale);
  m_kind = column(m_kindBox, TextAlign::Start, "");
  m_kind->setFlexGrow(1.0F);
  m_dimensionsBox = static_cast<Flex*>(m_row->addChild(ui::row({.align = FlexAlign::Center})));
  m_dimensions = column(m_dimensionsBox, TextAlign::Start, "tnum");
  m_dimensions->setFlexGrow(1.0F);
  m_duration = column(m_row, TextAlign::End, "tnum");
  // Duration is right aligned like Size; Artist starts one column gap after it.
  m_artistBox = static_cast<Flex*>(m_row->addChild(ui::row({.align = FlexAlign::Center})));
  m_artistBox->setPadding(0.0F, 0.0F, 0.0F, kKindPad * scale);
  m_artist = column(m_artistBox, TextAlign::Start, "");
  m_artist->setFlexGrow(1.0F);
  m_chevron = static_cast<Glyph*>(m_row->addChild(ui::glyph({.glyph = std::string("chevron-right"),
                                                            .glyphSize = Tokens::sizeSymbolInline * scale,
                                                            .color = colorSpecFromRole(ColorRole::Label3)})));
}

void FileListRow::bind(Renderer& renderer, const FileInfo& info, float width, FileCellState state) {
  describe(*this, info, state);
  const float s = m_scale;
  const float h = std::ceil(Tokens::sizeRowCompact * s);
  setSize(width, h);
  setOpacity(itemOpacity(state));
  const ListColumnLayout* layout = state.columnLayout.get();
  const Columns cols = state.nameOnly ? Columns{} : columnsFor(width, s, !state.where.empty(), state.extraColumns, layout);
  if (const auto order = layout != nullptr ? layout->order : ListColumnLayout{}.order; order != m_order) {
    m_order = order;
    const std::array<Node*, ListColumnLayout::kCount> nodes{m_dateBox, m_size, m_kindBox, m_dimensionsBox, m_duration, m_artistBox};
    for (std::size_t i = 0; i < order.size(); ++i) {
      m_row->insertChildAt(2 + i, m_row->removeChild(nodes[order[i]])); // after the name and Where
    }
  }

  m_icon->bind(renderer, info, state.path, state.thumbnails);
  // Mockup .hit b: the matched text 500 on an accent 20 % r2 pill.
  const std::string shown = shownFileName(info, state.hideExtension);
  const auto hit = matchRange(shown, state.match);
  const std::string_view full = shown;
  m_name->setUseMarkup(hit.has_value());
  m_name->setText(!hit ? shown
                       : escaped(full.substr(0, hit->first)) + "<span weight=\"500\">" +
                             escaped(full.substr(hit->first, hit->second - hit->first)) + "</span>" +
                             escaped(full.substr(hit->second)));
  m_name->setColor(colorSpecFromRole(ColorRole::Label1));
  // Mockup .disc: 12 wide, label_3; files keep the slot so names line up; 16 indent per level.
  using Disclosure = FileCellState::Disclosure;
  const bool disc = state.disclosure != Disclosure::None && !state.nameOnly;
  const float indent = disc ? static_cast<float>(std::max(0, state.depth)) * Tokens::spaceP16 * s : 0.0F;
  // The name row's gap sits after the indent box; a zero indent drops the box from layout.
  m_indent->setVisible(indent > 0.0F);
  m_indent->setParticipatesInLayout(indent > 0.0F);
  m_indent->setMinWidth(std::max(0.0F, indent - Tokens::spaceP8 * s));
  m_indent->setMaxWidth(std::max(0.0F, indent - Tokens::spaceP8 * s));
  m_disclosure->setVisible(disc);
  m_disclosure->setParticipatesInLayout(disc);
  m_disclosure->setOpacity(state.disclosure == Disclosure::Leaf ? 0.0F : 1.0F);
  m_disclosure->setGlyph(state.disclosure == Disclosure::Expanded ? "chevron-down" : "chevron-right");
  m_mark->setVisible(state.mark.has_value());
  m_mark->setParticipatesInLayout(state.mark.has_value());
  if (state.mark) {
    m_mark->setFill(*state.mark);
  }
  const auto setColumn = [&](Node* node, Label* label, float w, const std::string& text) {
    node->setVisible(w > 0.0F);
    node->setParticipatesInLayout(w > 0.0F);
    if (auto* flex = dynamic_cast<Flex*>(node)) {
      flex->setMinWidth(w);
      flex->setMaxWidth(w);
    } else {
      label->setMinWidth(w);
      label->setMaxWidth(w);
    }
    label->setText(text);
    label->setColor(colorSpecFromRole(ColorRole::Label2));
  };
  // Until the background stat reaches this row, Date and Size stay blank (FB-SPEED).
  const auto setPadded = [&](Flex* box, Label* label, ListColumnLayout::Column column, const std::string& text) {
    const float w = cols.at(column);
    const float pad = leadPad(column, cols, layout, s);
    box->setPadding(0.0F, 0.0F, 0.0F, pad);
    setColumn(box, label, w, text);
    label->setMaxWidth(std::max(0.0F, w - pad));
  };
  setPadded(m_dateBox, m_date, ListColumnLayout::Date, info.pendingStat ? std::string() : formatFileDate(info.mtimeNs));
  setColumn(m_size, m_size, cols.size, info.isDir ? (state.folderSize.empty() ? std::string("—") : state.folderSize) : info.pendingStat ? std::string() : formatFileSize(info.size));
  setColumn(m_where, m_where, cols.where, state.where);
  setPadded(m_kindBox, m_kind, ListColumnLayout::Kind, fileKindLabel(info));
  setPadded(m_dimensionsBox, m_dimensions, ListColumnLayout::Dimensions, state.dimensions);
  setColumn(m_duration, m_duration, cols.duration, state.duration);
  setPadded(m_artistBox, m_artist, ListColumnLayout::Artist, state.artist);
  const bool chevron = state.nameOnly && info.isDir;
  m_chevron->setVisible(chevron);
  m_chevron->setParticipatesInLayout(chevron);

  const float inset = (state.nameOnly ? kColumnRowInset : kRowInset) * s;
  m_background->setPosition(inset, 0.0F);
  m_background->setSize(std::max(0.0F, width - inset - inset), h);
  m_background->setFill(state.selected && state.inactive ? colorSpecFromRole(ColorRole::Fill2)
                        : state.selected || state.dropTarget ? selectionTint()
                        : state.hovered ? colorSpecFromRole(ColorRole::Fill1)
                                        : clearColorSpec());
  if (state.dropTarget) {
    m_background->setBorder(colorSpecFromRole(ColorRole::Accent), Style::focusRingWidth * s);
  } else if (state.cursor) {
    m_background->setBorder(focusRingColorSpec(), Style::focusRingWidth * s);
  } else {
    m_background->setBorder(clearColorSpec(), 0.0F);
  }
  m_inset = inset;
  m_row->setPosition(inset, 0.0F);
  m_row->setSize(std::max(0.0F, width - inset - inset), h);
  m_row->layout(renderer);
  if (state.columnsFrom != nullptr) {
    layoutLeavingColumns(renderer, line(), *state.columnsFrom);
  } else {
    slide({}, 0.0F, 0.0F);
  }

  bool pill = false;
  if (hit) {
    TextFont font = m_name->font();
    const float size = m_name->fontSize();
    const float before = renderer.measureText(full.substr(0, hit->first), size, font).width;
    font.weight = FontWeight::Medium;
    const float matchW = renderer.measureText(full.substr(hit->first, hit->second - hit->first), size, font).width;
    const float total = renderer.measureText(m_name->text(), size, m_name->font(), 0.0F, 0, TextAlign::Start,
                                             TextEllipsize::End, true).width;
    // A middle ellipsis keeps the first half of the name in place.
    const float room = m_name->width();
    pill = total <= room + 0.5F || before + matchW <= room / 2.0F;
    if (pill) {
      const float lineH = Tokens::spaceP16 * s;
      m_match->setPosition(m_name->x() + m_name->textBaseX() + before, std::round(m_name->y() + (m_name->height() - lineH) / 2.0F));
      m_match->setSize(matchW, lineH);
      m_match->setFill(colorSpecFromRole(ColorRole::Accent, 0.20F));
    }
  }
  m_match->setVisible(pill);
}

ListLine FileListRow::line() const {
  return {.name = m_nameBox, .columns = {m_where, m_dateBox, m_size, m_kindBox, m_dimensionsBox, m_duration, m_artistBox}};
}

void FileListRow::slide(const ListLinePlaces& from, float left, float room) {
  slideColumns(line(), from, left);
  const float laid = std::max(0.0F, width() - m_inset - m_inset);
  m_background->setFrameSize(std::max(0.0F, laid + room), height());
  m_background->setTranslation(Style::rtl() ? -room : 0.0F, 0.0F);
}

FileGroupHeader::FileGroupHeader(float scale) : m_scale(scale) {
  m_title = static_cast<Label*>(addChild(ui::label({.fontSize = Style::fontSizeBody * scale, .fontWeight = FontWeight::SemiBold,
                                                   .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1})));
  m_count = static_cast<Label*>(addChild(ui::label({.fontSize = Style::fontSizeCaption * scale, .fontWeight = FontWeight::Medium,
                                                   .fontFeatures = std::string("tnum"),
                                                   .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1})));
  m_rule = static_cast<Box*>(addChild(ui::box({.fill = colorSpecFromRole(ColorRole::Separator)})));
}

void FileGroupHeader::bind(Renderer& renderer, const std::string& title, std::size_t count, float width, float height,
                           float inset) {
  const float s = m_scale;
  setSize(width, height);
  Accessible& a = accessibleState();
  a.role = AccessibleRole::Label;
  a.name = title;
  m_title->setText(title);
  m_title->setMaxWidth(std::max(1.0F, width - 2.0F * inset - Tokens::spaceP48 * s));
  m_title->layout(renderer);
  m_count->setText(std::to_string(count));
  m_count->layout(renderer);
  const float y = std::round((height - m_title->height()) / 2.0F);
  m_title->setPosition(inset, y);
  m_count->setPosition(inset + m_title->width() + Tokens::spaceP8 * s,
                       std::round(y + (m_title->height() - m_count->height()) / 2.0F));
  const float rule = Style::borderWidth * s;
  m_rule->setPosition(inset, height - rule);
  m_rule->setSize(std::max(0.0F, width - inset - inset), rule);
  m_rule->setTranslation(0.0F, 0.0F);
  m_inset = inset;
}

void FileGroupHeader::slide(float room) {
  m_rule->setFrameSize(std::max(0.0F, width() - m_inset - m_inset + room), m_rule->height());
  m_rule->setTranslation(Style::rtl() ? -room : 0.0F, 0.0F);
}
