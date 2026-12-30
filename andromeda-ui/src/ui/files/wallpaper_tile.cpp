#include "ui/files/wallpaper_tile.h"

#include "core/input/cursor_shape.h"
#include "i18n/i18n.h"
#include "render/animation/animation_manager.h"
#include "render/core/renderer.h"
#include "render/core/thumbnail_service.h"
#include "render/scene/accessible.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <memory>
#include <utility>

namespace {

  bool parseColorWallpaperPath(std::string_view path, Color& out) {
    constexpr std::string_view kPrefix = "color:";
    if (!path.starts_with(kPrefix)) {
      return false;
    }
    return tryParseHexColor(path.substr(kPrefix.size()), out);
  }

  [[nodiscard]] float overlayControlSize(float contentScale) { return Style::controlHeight * contentScale; }

  // Star hit box sits flush in the thumbnail's top-right corner, glyph centered inside it.
  [[nodiscard]] float starButtonSize(float contentScale) { return overlayControlSize(contentScale); }

  [[nodiscard]] float starShadowOffset(float contentScale) { return std::max(0.5F, 1.0F * contentScale); }

  // Theme-mode badge: a snug pill around its caption-sized glyph.
  [[nodiscard]] float modeBadgeSize(float contentScale) {
    return (Style::fontSizeCaption + Style::spaceXs * 2.0F) * contentScale;
  }

  // The ring sits focusRingGap outside the thumbnail, so the tile padding must hold ring + gap.
  [[nodiscard]] float tilePadding(float contentScale) { return Tokens::spaceP4 * contentScale; }
  [[nodiscard]] float thumbRadius(float contentScale) { return Style::scaledRadius(Tokens::radiusR12, contentScale); }
  constexpr const float& kCheckBadge = Tokens::spaceP20;
  constexpr const float& kCheckInset = Tokens::spaceP8;

  void applyStarGlyphStyle(Glyph* glyph, const ColorSpec& fill, float contentScale) {
    if (glyph == nullptr) {
      return;
    }
    glyph->setColor(fill);
    const float offset = starShadowOffset(contentScale);
    glyph->setShadow(colorSpecFromRole(ColorRole::Shadow, 0.58F), 0.0F, offset);
  }

  [[nodiscard]] bool
  starRegionContains(float cellWidth, float /*cellHeight*/, float contentScale, float localX, float localY) {
    const float padding = tilePadding(contentScale);
    const float frameWidth = std::max(0.0F, cellWidth - padding * 2.0F);
    const float btnSize = starButtonSize(contentScale);
    const float starX = padding + frameWidth - btnSize;
    const float starY = padding;
    return localX >= starX && localX < starX + btnSize && localY >= starY && localY < starY + btnSize;
  }

} // namespace

bool WallpaperTile::hitTestStarRegion(
    float cellWidth, float cellHeight, float contentScale, float localX, float localY
) noexcept {
  return starRegionContains(cellWidth, cellHeight, contentScale, localX, localY);
}

TooltipAnchorInsets
WallpaperTile::starTooltipAnchorInsets(float cellWidth, float cellHeight, float contentScale) noexcept {
  const float padding = tilePadding(contentScale);
  const float btnSize = starButtonSize(contentScale);
  return TooltipAnchorInsets{
      .top = padding,
      .right = padding,
      .bottom = std::max(0.0F, cellHeight - padding - btnSize),
      .left = std::max(0.0F, cellWidth - padding - btnSize),
  };
}

WallpaperTile::WallpaperTile(float cellWidth, float cellHeight, float contentScale)
    : m_cellWidth(cellWidth), m_cellHeight(cellHeight), m_contentScale(contentScale) {
  setAcceptedButtons(InputArea::buttonMask(BTN_LEFT));
  setCursorShape(CursorShape::Pointer);
  setOnClick([this](const InputArea::PointerData&) {
    if (m_hasEntry && m_onClick) {
      m_onClick(m_entry);
    }
  });
  setOnMotion([this](const InputArea::PointerData&) {
    if (m_hasEntry && m_onMotion) {
      m_onMotion();
    }
  });
  setOnEnter([this](const InputArea::PointerData&) {
    if (m_hasEntry && m_onEnter) {
      m_onEnter();
    }
  });
  setOnLeave([this] {
    if (m_hasEntry && m_onLeave) {
      m_onLeave();
    }
  });

  const float frameRadius = thumbRadius(m_contentScale);
  const float badgeSize = modeBadgeSize(m_contentScale);

  addChild(ui::box({
      .out = &m_ring,
      .radius = frameRadius + (Style::focusRingWidth + Style::focusRingGap) * m_contentScale,
      .participatesInLayout = false,
  }));

  auto layout = ui::column({
      .out = &m_layout,
      .align = FlexAlign::Center,
  });
  addChild(std::move(layout));

  m_layout->addChild(
      ui::box({
          .out = &m_thumbHost,
          .radius = frameRadius,
          .configure = [frameRadius](Box& box) {
            box.setRadius(frameRadius);
            box.setClipChildren(true);
          },
      })
  );

  m_thumbHost->addChild(
      ui::image({
          .out = &m_thumb,
          .fit = ImageFit::Cover,
          .radius = frameRadius,
          .participatesInLayout = false,
      })
  );

  m_thumbHost->addChild(
      ui::glyph({
          .out = &m_folderGlyph,
          .glyph = "folder",
          .color = colorSpecFromRole(ColorRole::Label2),
          .visible = false,
          .participatesInLayout = false,
      })
  );

  m_thumbHost->addChild(
      ui::glyph({
          .out = &m_loadingGlyph,
          .glyph = "hourglass-empty",
          .color = colorSpecFromRole(ColorRole::Label1, 0.5F),
          .visible = false,
          .participatesInLayout = false,
      })
  );

  m_thumbHost->addChild(
      ui::glyph({
          .out = &m_starGlyph,
          .glyph = "star",
          .glyphSize = Style::fontSizeBody * m_contentScale,
          .color = colorSpecFromRole(ColorRole::Label1),
          .participatesInLayout = false,
      })
  );

  applyStarVisualState();

  m_thumbHost->addChild(
      ui::glyph({
          .out = &m_liveGlyph,
          .glyph = "media-play",
          .glyphSize = Style::fontSizeCaption * m_contentScale,
          .visible = false,
          .participatesInLayout = false,
      })
  );
  applyStarGlyphStyle(m_liveGlyph, fixedColorSpec(rgba(1.0F, 1.0F, 1.0F, 0.94F)), m_contentScale);

  m_thumbHost->addChild(
      ui::button({
          .out = &m_modeBadge,
          .glyph = "sun",
          .glyphSize = Style::fontSizeCaption * m_contentScale,
          .variant = ButtonVariant::Default,
          .minWidth = badgeSize,
          .minHeight = badgeSize,
          .padding = Style::spaceXs * m_contentScale * 0.5F,
          .radius = Style::scaledRadiusSm(m_contentScale),
          .visible = false,
          .participatesInLayout = false,
      })
  );

  m_thumbHost->addChild(ui::box({
      .out = &m_checkBadge,
      .fill = colorSpecFromRole(ColorRole::Accent),
      .radius = kCheckBadge * 0.5F * m_contentScale,
      .visible = false,
      .participatesInLayout = false,
  }));
  m_checkBadge->setFrameSize(kCheckBadge * m_contentScale, kCheckBadge * m_contentScale);
  m_checkBadge->addChild(ui::glyph({
      .glyph = "check",
      .glyphSize = Tokens::sizeSymbol * 0.75F * m_contentScale,
      .color = colorSpecFromRole(ColorRole::OnAccent),
      .participatesInLayout = false,
  }));

  m_layout->addChild(
      ui::label({
          .out = &m_label,
          .fontSize = Tokens::typeFootnote.size * m_contentScale,
          .color = colorSpecFromRole(ColorRole::Label2),
          .maxLines = 1,
      })
  );

  setCellSize(cellWidth, cellHeight);
}

WallpaperTile::~WallpaperTile() {
  cancelThumbScaleAnimation();
  releaseThumbnail();
}

void WallpaperTile::setThumbnailService(ThumbnailService* service) {
  if (m_thumbnails == service) {
    return;
  }
  releaseThumbnail();
  m_thumbnails = service;
  if (m_hasEntry && !m_entry.isDir && m_thumbnails != nullptr) {
    m_thumbPath = m_entry.absPath.string();
    // Acquisition is deferred to refreshThumbnail once the display size is known.
  }
}

void WallpaperTile::layoutThumbOverlays() {
  if (m_thumbHost == nullptr || m_thumbFrameWidth <= 0.0F || m_thumbFrameHeight <= 0.0F) {
    return;
  }

  const float w = m_thumbFrameWidth;
  const float h = m_thumbFrameHeight;

  if (m_thumb != nullptr) {
    m_thumb->setPosition(0.0F, 0.0F);
    m_thumb->setFrameSize(w, h);
  }

  if (m_ring != nullptr) {
    const float out = (Style::focusRingWidth + Style::focusRingGap) * m_contentScale;
    const float pad = tilePadding(m_contentScale);
    m_ring->setPosition(pad - out, pad - out);
    m_ring->setFrameSize(w + out * 2.0F, h + out * 2.0F);
  }

  if (m_checkBadge != nullptr) {
    const float inset = kCheckInset * m_contentScale;
    m_checkBadge->setPosition(inset, inset);
    for (const auto& child : m_checkBadge->children()) {
      child->setPosition(
          std::round((m_checkBadge->width() - child->width()) * 0.5F),
          std::round((m_checkBadge->height() - child->height()) * 0.5F)
      );
    }
  }

  if (m_starGlyph != nullptr) {
    const float hitSize = starButtonSize(m_contentScale);
    const float glyphW = m_starGlyph->width() > 0.0F ? m_starGlyph->width() : hitSize;
    const float glyphH = m_starGlyph->height() > 0.0F ? m_starGlyph->height() : hitSize;
    m_starGlyph->setPosition(
        std::round(w - hitSize + (hitSize - glyphW) * 0.5F), std::round((hitSize - glyphH) * 0.5F)
    );
  }

  if (m_liveGlyph != nullptr) {
    const float corner = starButtonSize(m_contentScale);
    m_liveGlyph->setPosition(
        std::round(w - (corner + m_liveGlyph->width()) * 0.5F), std::round(h - (corner + m_liveGlyph->height()) * 0.5F)
    );
  }

  if (m_modeBadge != nullptr) {
    const float btnW = m_modeBadge->width() > 0.0F ? m_modeBadge->width() : modeBadgeSize(m_contentScale);
    const float btnH = m_modeBadge->height() > 0.0F ? m_modeBadge->height() : btnW;
    // Center the badge on the same corner offset as the star so both overlays mirror each other.
    const float cornerBox = starButtonSize(m_contentScale);
    m_modeBadge->setPosition(std::round((cornerBox - btnW) * 0.5F), std::round(h - btnH - (cornerBox - btnH) * 0.5F));
    m_modeBadge->setSize(btnW, btnH);
  }

  if (m_folderGlyph != nullptr) {
    const float folderSize = m_folderGlyph->width() > 0.0F ? m_folderGlyph->width() : std::min(w, h) * 0.45F;
    m_folderGlyph->setPosition(std::round((w - folderSize) * 0.5F), std::round((h - folderSize) * 0.5F));
  }

  if (m_loadingGlyph != nullptr) {
    const float loadingSize = m_loadingGlyph->width() > 0.0F ? m_loadingGlyph->width() : std::min(w, h) * 0.32F;
    m_loadingGlyph->setPosition(std::round((w - loadingSize) * 0.5F), std::round((h - loadingSize) * 0.5F));
  }
}

float WallpaperTile::captionHeight(float contentScale) noexcept {
  return Tokens::spaceP4 * contentScale + Tokens::typeFootnote.size * contentScale * 1.4F;
}

void WallpaperTile::setShowName(bool showName) {
  if (m_showName == showName) {
    return;
  }
  m_showName = showName;
  if (m_label != nullptr) {
    m_label->setVisible(showName);
  }
  setCellSize(m_cellWidth, m_cellHeight);
}

void WallpaperTile::setShowStar(bool showStar) {
  m_showStar = showStar;
  if (m_starGlyph != nullptr) {
    m_starGlyph->setVisible(showStar && m_hasEntry && !m_entry.isDir);
  }
}

void WallpaperTile::setCellSize(float cellWidth, float cellHeight) {
  m_cellWidth = cellWidth;
  m_cellHeight = cellHeight;
  setSize(cellWidth, cellHeight);

  const float padding = tilePadding(m_contentScale);
  const float innerGap = Tokens::spaceP4 * m_contentScale;
  const float captionH = m_showName ? captionHeight(m_contentScale) : 0.0F;
  m_thumbFrameWidth = std::max(0.0F, cellWidth - padding * 2.0F);
  m_thumbFrameHeight = std::max(0.0F, cellHeight - padding * 2.0F - captionH);

  if (m_layout != nullptr) {
    m_layout->setGap(m_showName ? innerGap : 0.0F);
    m_layout->setPadding(padding);
    m_layout->setFrameSize(cellWidth, cellHeight);
  }
  if (m_thumbHost != nullptr) {
    m_thumbHost->setFrameSize(m_thumbFrameWidth, m_thumbFrameHeight);
  }
  if (m_folderGlyph != nullptr) {
    m_folderGlyph->setGlyphSize(std::min(m_thumbFrameWidth, m_thumbFrameHeight) * 0.45F);
  }
  if (m_loadingGlyph != nullptr) {
    m_loadingGlyph->setGlyphSize(std::min(m_thumbFrameWidth, m_thumbFrameHeight) * 0.32F);
  }
  if (m_label != nullptr) {
    m_label->setMaxWidth(m_thumbFrameWidth);
  }

  layoutThumbOverlays();
}

void WallpaperTile::doLayout(Renderer& renderer) {
  InputArea::doLayout(renderer);
  if (m_starGlyph != nullptr) {
    m_starGlyph->measure(renderer);
  }
  if (m_liveGlyph != nullptr) {
    m_liveGlyph->measure(renderer);
  }
  layoutThumbOverlays();
  if (m_modeBadge != nullptr) {
    m_modeBadge->layout(renderer);
  }
}

void WallpaperTile::setEntry(const WallpaperEntry& entry, Renderer& renderer) {
  const std::string pathString = entry.isDir ? std::string{} : entry.absPath.string();
  const bool sameEntry =
      m_hasEntry && m_entry.absPath == entry.absPath && m_entry.name == entry.name && m_entry.isDir == entry.isDir;
  if (sameEntry) {
    setVisible(true);
    refreshThumbnail(renderer);
    return;
  }

  if (m_thumbPath != pathString) {
    releaseThumbnail();
  }

  m_entry = entry;
  m_hasEntry = true;
  m_missingFile = false;
  setVisible(true);

  m_label->setText(entry.name);
  m_liveGlyph->setVisible(entry.live);
  setAccessible({
      .role = AccessibleRole::ListItem,
      .name = entry.live ? i18n::tr("file-browser.wallpaper-live", "name", entry.name) : entry.name,
      .actionName = "activate",
  });

  if (m_starGlyph != nullptr) {
    m_starGlyph->setVisible(m_showStar && !entry.isDir);
  }

  if (entry.isDir) {
    m_thumb->clear(renderer);
    m_thumb->setVisible(false);
    m_loadingThumbnail = false;
    if (m_thumbHost != nullptr) {
      m_thumbHost->setFill(clearColorSpec());
    }
    if (m_folderGlyph != nullptr) {
      m_folderGlyph->setVisible(true);
    }
    if (m_loadingGlyph != nullptr) {
      m_loadingGlyph->setVisible(false);
    }
    if (m_modeBadge != nullptr) {
      m_modeBadge->setVisible(false);
    }
    applyVisualState();
    layoutThumbOverlays();
    return;
  }

  if (m_folderGlyph != nullptr) {
    m_folderGlyph->setVisible(false);
  }
  if (m_loadingGlyph != nullptr) {
    m_loadingGlyph->setVisible(false);
  }

  Color colorFill;
  if (parseColorWallpaperPath(pathString, colorFill)) {
    m_thumbPath.clear();
    m_thumb->clear(renderer);
    m_thumb->setVisible(false);
    m_loadingThumbnail = false;
    if (m_thumbHost != nullptr) {
      m_thumbHost->setFill(fixedColorSpec(colorFill));
    }
    applyVisualState();
    layoutThumbOverlays();
    return;
  }

  if (m_thumbHost != nullptr) {
    m_thumbHost->setFill(clearColorSpec());
  }
  m_thumb->setVisible(true);
  m_thumbPath = pathString;

  std::error_code ec;
  if (!pathString.empty() && !std::filesystem::exists(entry.absPath, ec)) {
    m_missingFile = true;
    m_thumb->clear(renderer);
    m_thumb->setVisible(false);
    if (m_loadingGlyph != nullptr) {
      m_loadingGlyph->setVisible(true);
      m_loadingGlyph->setGlyph("photo-off");
    }
    applyVisualState();
    layoutThumbOverlays();
    return;
  }

  if (m_thumbnails == nullptr) {
    m_thumb->clear(renderer);
    applyVisualState();
    layoutThumbOverlays();
    return;
  }

  refreshThumbnail(renderer);
  applyVisualState();
  layoutThumbOverlays();
}

void WallpaperTile::clearEntry(Renderer& renderer) {
  if (!m_hasEntry && !visible()) {
    return;
  }
  releaseThumbnail();
  if (m_thumb != nullptr) {
    m_thumb->clear(renderer);
  }
  if (m_folderGlyph != nullptr) {
    m_folderGlyph->setVisible(false);
  }
  if (m_loadingGlyph != nullptr) {
    m_loadingGlyph->setVisible(false);
  }
  m_hasEntry = false;
  m_selected = false;
  m_current = false;
  m_hoveredVisual = false;
  m_loadingThumbnail = false;
  applyVisualState();
  setVisible(false);
}

void WallpaperTile::refreshThumbnail(Renderer& renderer) {
  if (!m_hasEntry || m_entry.isDir || m_thumb == nullptr) {
    return;
  }
  if (m_thumbnails == nullptr || m_thumbPath.empty()) {
    m_thumb->clear(renderer);
    return;
  }

  // Decode the thumbnail at the tile's physical display size so it stays crisp
  // under ui_scale / fractional scaling instead of upscaling the 192px default.
  const int targetPx = thumbnailTargetPx(renderer);
  if (targetPx > 0 && targetPx != m_thumbTargetPx) {
    if (m_thumbTargetPx > 0) {
      m_thumbnails->release(m_thumbPath, m_thumbTargetPx);
    }
    (void)m_thumbnails->acquire(m_thumbPath, targetPx);
    m_thumbTargetPx = targetPx;
  }
  if (m_thumbTargetPx <= 0) {
    m_thumb->clear(renderer);
    return;
  }

  const TextureHandle handle = m_thumbnails->peek(m_thumbPath, m_thumbTargetPx);
  if (handle.id != 0) {
    m_loadingThumbnail = false;
    m_thumb->setExternalTexture(renderer, handle);
    m_thumb->setVisible(true);
    if (m_loadingGlyph != nullptr) {
      m_loadingGlyph->setVisible(false);
    }
  } else {
    m_loadingThumbnail = true;
    m_thumb->clear(renderer);
    m_thumb->setVisible(false);
    if (m_loadingGlyph != nullptr) {
      m_loadingGlyph->setVisible(true);
    }
  }
}

void WallpaperTile::releaseThumbnail() {
  if (!m_thumbPath.empty() && m_thumbnails != nullptr && m_thumbTargetPx > 0) {
    m_thumbnails->release(m_thumbPath, m_thumbTargetPx);
  }
  m_thumbPath.clear();
  m_thumbTargetPx = 0;
}

int WallpaperTile::thumbnailTargetPx(const Renderer& renderer) const {
  const float scale = std::max(1.0F, renderer.renderScale());
  const float basis = std::max(m_cellWidth, m_cellHeight);
  if (basis <= 0.0F) {
    return 0;
  }
  return static_cast<int>(std::lround(basis * scale));
}

void WallpaperTile::setSelected(bool selected) {
  if (m_selected == selected) {
    return;
  }
  m_selected = selected;
  applyVisualState();
}

void WallpaperTile::setCurrent(bool current) {
  if (m_current == current) {
    return;
  }
  m_current = current;
  applyVisualState();
}

void WallpaperTile::setOnTileClick(ClickCallback callback) { m_onClick = std::move(callback); }
void WallpaperTile::setOnStarClick(std::function<void(const WallpaperEntry&)> callback) {
  m_onStarClick = std::move(callback);
}

void WallpaperTile::setFavoriteState(bool favorited, Badge badge) {
  m_favorited = favorited;
  m_badge = badge;
  if (m_starGlyph != nullptr) {
    m_starGlyph->setVisible(m_showStar && m_hasEntry && !m_entry.isDir);
  }
  if (m_modeBadge != nullptr) {
    if (badge == Badge::Light) {
      m_modeBadge->setGlyph("sun");
      m_modeBadge->setVisible(true);
    } else if (badge == Badge::Dark) {
      m_modeBadge->setGlyph("moon");
      m_modeBadge->setVisible(true);
    } else {
      m_modeBadge->setVisible(false);
    }
  }
  applyStarVisualState();
  applyVisualState();
  layoutThumbOverlays();
}
void WallpaperTile::setOnTileMotion(HoverCallback callback) { m_onMotion = std::move(callback); }
void WallpaperTile::setOnTileEnter(HoverCallback callback) { m_onEnter = std::move(callback); }
void WallpaperTile::setOnTileLeave(HoverCallback callback) { m_onLeave = std::move(callback); }

void WallpaperTile::setHoveredVisual(bool hovered) {
  if (m_hoveredVisual == hovered) {
    return;
  }
  m_hoveredVisual = hovered;
  applyVisualState();
}

void WallpaperTile::setStarHovered(bool hovered) {
  if (m_starHoveredVisual == hovered) {
    return;
  }
  m_starHoveredVisual = hovered;
  applyStarVisualState();
}

void WallpaperTile::applyThumbScale(float scale) {
  m_thumbScale = scale;
  if (m_thumbHost != nullptr) {
    m_thumbHost->setScale(scale);
  }
}

void WallpaperTile::animateThumbScale(float targetScale) {
  if (std::abs(m_thumbScaleTarget - targetScale) <= 0.001F) {
    return;
  }

  m_thumbScaleTarget = targetScale;
  if (m_thumbHost == nullptr) {
    m_thumbScale = targetScale;
    return;
  }

  if (animationManager() == nullptr) {
    applyThumbScale(targetScale);
    return;
  }

  m_thumbScaleAnimId = animationManager()->drive(
      m_thumbScaleAnimId, m_thumbScale, targetScale,
      Style::spring(targetScale > m_thumbScale ? Tokens::springSnap : Tokens::springMove),
      [this](float value) { applyThumbScale(value); }, [this] { m_thumbScaleAnimId = 0; }, this, 0.0F, Unit::Scale,
      true
  );
  markPaintDirty();
}

void WallpaperTile::cancelThumbScaleAnimation() {
  if (m_thumbScaleAnimId != 0 && animationManager() != nullptr) {
    animationManager()->cancel(m_thumbScaleAnimId);
  }
  m_thumbScaleAnimId = 0;
}

void WallpaperTile::applyStarVisualState() {
  if (m_starGlyph == nullptr) {
    return;
  }

  if (m_favorited) {
    m_starGlyph->setGlyph("star-filled");
    applyStarGlyphStyle(m_starGlyph, colorSpecFromRole(ColorRole::AccentText), m_contentScale);
  } else if (m_starHoveredVisual) {
    m_starGlyph->setGlyph("star");
    applyStarGlyphStyle(m_starGlyph, colorSpecFromRole(ColorRole::AccentText), m_contentScale);
  } else {
    m_starGlyph->setGlyph("star");
    // High-contrast overlay on arbitrary thumbnails: no pill/background, just fill + shadow.
    applyStarGlyphStyle(m_starGlyph, fixedColorSpec(rgba(1.0F, 1.0F, 1.0F, 0.94F)), m_contentScale);
  }
}

void WallpaperTile::applyVisualState() {
  if (m_thumbHost == nullptr || m_thumb == nullptr) {
    return;
  }
  setOpacity(Style::enabledOpacity(!m_missingFile));
  setZIndex(m_hoveredVisual ? 1 : 0);
  animateThumbScale(m_hoveredVisual && !m_selected ? 1.02F : 1.0F);
  m_thumb->setTint(rgba(1.0F, 1.0F, 1.0F, 1.0F));

  const float ringWidth = Style::focusRingWidth * m_contentScale;
  if (m_ring != nullptr) {
    if (m_selected) {
      m_ring->setBorder(colorSpecFromRole(ColorRole::Accent), ringWidth);
    } else if (m_current) {
      m_ring->setBorder(colorSpecFromRole(ColorRole::Label1), ringWidth);
    } else {
      m_ring->clearBorder();
    }
  }
  if (m_checkBadge != nullptr) {
    m_checkBadge->setVisible(m_current && !m_entry.isDir);
  }
  m_label->setColor(colorSpecFromRole(m_current ? ColorRole::Label1 : ColorRole::Label2));
  m_label->setFontWeight(m_current ? FontWeight::SemiBold : FontWeight::Normal);

  m_thumbHost->setFill(colorSpecFromRole(ColorRole::Fill1));
  m_thumbHost->setBorder(colorSpecFromRole(ColorRole::Stroke), 0.5F * m_contentScale);
  m_thumb->setBorder(clearColorSpec(), 0.0F);
}
