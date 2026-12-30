#pragma once

#include "render/scene/accessible.h"
#include "render/scene/input_dispatcher.h"

// Launcher helpers and row nodes shared by the launcher_panel*.cpp files.

#include "shell/launcher/launcher_panel.h"
#include "config/app_icon_settings.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "core/input/key_modifiers.h"
#include "core/input/key_symbols.h"
#include "core/input/keybind_matcher.h"
#include "core/signal.h"
#include "core/ui_phase.h"
#include "core/input/cursor_shape.h"
#include "i18n/i18n.h"
#include "launcher/launcher_provider.h"
#include "launcher/launcher_settings.h"
#include "launcher/provider_roles.h"
#include "launcher/search_ranker.h"
#include "render/animation/animation_manager.h"
#include "render/core/async_texture_cache.h"
#include "render/core/renderer.h"
#include "render/scene/input_area.h"
#include "render/scene/node.h"
#include "system/pinned_apps.h"
#include "core/log.h"
#include "shell/panel/panel_manager.h"
#include "ui/controls/glyph.h"
#include "ui/controls/image.h"
#include "shell/profile/avatar_path.h"
#include "app_catalog/desktop_entry.h"
#include "time/time_format.h"
#include "system/distro_info.h"
#include "ui/app_icon_colorization.h"
#include "ui/builders.h"
#include "ui/controls/context_menu_popup.h"
#include "ui/controls/scroll_view.h"
#include "ui/controls/progress_bar.h"
#include "ui/controls/slider.h"
#include "ui/controls/toggle.h"
#include "ui/controls/virtual_list_view.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "util/fuzzy_match.h"
#include "util/string_utils.h"
#include "tokens/launcher.h"
#include "tokens/launcher_start.h"
#include "tokens/page_dots.h"
#include "tokens/range.h"
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <format>
#include <filesystem>
#include <functional>
#include <memory>
#include <string_view>
#include <tuple>
#include <utility>

namespace launcher_detail {

  constexpr Logger kLog("launcher");

  // The first visible node of type T in a launcher cell, depth first.
  template <typename T> const Node* firstVisible(const Node& node) {
    if (!node.visible()) {
      return nullptr;
    }
    if (dynamic_cast<const T*>(&node) != nullptr) {
      return &node;
    }
    for (const auto& child : node.children()) {
      if (const Node* found = firstVisible<T>(*child); found != nullptr) {
        return found;
      }
    }
    return nullptr;
  }

  // The cell's icon, an image or else a symbol: the pixels an app launch starts from.
  inline const Node* cellIcon(const Node& cell) {
    const Node* image = firstVisible<Image>(cell);
    return image != nullptr ? image : firstVisible<Glyph>(cell);
  }

  constexpr std::size_t kRowOverscan = 3;
  constexpr float kSheetSymbolShare = 0.7F; // a symbol beside app icons of the same box reads as heavy as they do
  constexpr float kBehindOpacity = 0.42F; // result rows behind the open actions
  // Minimum trimmed query length before prefixed opt-in providers join the global search.
  constexpr float kIconSizeDefault = 32.0F;
  constexpr std::size_t kAppGridColumns = 6;
  // The apps grid beside the category list (rulebook 9.14).
  constexpr std::size_t kAppGridColumnsBesideCategories = 5;
  constexpr std::size_t kEmojiColumns = 12;
  constexpr std::size_t kMaxSectionColumns = kEmojiColumns;

  // Cell grids of the media modes: emoji glyphs, or sticker thumbnails.
  enum class CellGrid : std::uint8_t { None, Emoji, Sticker };

  [[nodiscard]] inline std::size_t cellColumns(CellGrid grid) {
    switch (grid) {
    case CellGrid::Emoji:
      return kEmojiColumns;
    case CellGrid::Sticker:
      return 4;
    case CellGrid::None:
      break;
    }
    return 0;
  }

  [[nodiscard]] inline float cellRowHeight(CellGrid grid) {
    switch (grid) {
    case CellGrid::Sticker:
      return Tokens::componentLauncherStickerCell;
    case CellGrid::Emoji:
      return Tokens::componentLauncherEmojiCell + Tokens::spaceP4;
    case CellGrid::None:
      break;
    }
    return Tokens::componentLauncherRow;
  }
  // Rulebook 9.14, the apps grid: field, grid rows with g 4, page dots, p.
  [[nodiscard]] inline float launcherSheetHeight() {
    const float rows = static_cast<float>(Tokens::componentLauncherRows);
    return Tokens::componentLauncherSearch + Tokens::componentLauncherResultsPadding + 2.0F * Tokens::spaceP8
        + rows * Tokens::componentLauncherCellHeight + (rows - 1.0F) * Tokens::spaceP4 + Tokens::componentPageDotsRow;
  }
  // The tallest result list (LauncherPanel::measureContentHeight): 8 rows under 3 section headers.
  [[nodiscard]] inline float launcherListSheetHeight() {
    return Tokens::componentLauncherSearch + Tokens::componentLauncherResultsPadding + Tokens::componentLauncherTabs
        + 3.0F * Tokens::componentLauncherSectionHeader + 8.0F * Tokens::componentLauncherRow;
  }
  // The emoji grid under its tabs and group strip, before its rows are there: Recent and the first group.
  [[nodiscard]] inline float launcherEmojiGridHeight(bool hasRecent) {
    const float cell = cellRowHeight(CellGrid::Emoji);
    return 2.0F * Tokens::componentLauncherSectionHeader + (hasRecent ? 0.0F : Tokens::componentLauncherRow)
        + std::floor(8.0F * Tokens::componentLauncherRow / cell) * cell;
  }
  constexpr std::string_view kAppsContext = "apps";
  [[nodiscard]] inline bool isAppsQuery(std::string_view query) { return query == kAppsContext; }
  [[nodiscard]] inline bool isTwoLineRow(const LauncherResult& result) { return result.presentation.starts_with("clipboard"); }
  // A sum or conversion: a card with the answer over what was typed.
  [[nodiscard]] inline bool isAnswerRow(const LauncherResult& result) { return result.presentation == "answer"; }
  [[nodiscard]] inline std::string formatByteSize(std::size_t bytes) {
    if (bytes < 1024) {
      return std::format("{} B", bytes);
    }
    if (bytes < 1024 * 1024) {
      return std::format("{:.1f} KB", static_cast<double>(bytes) / 1024.0);
    }
    return std::format("{:.1f} MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
  }
  // Tab order of the media modes; a mode shows only when its provider is registered.
  constexpr std::array<std::string_view, 4> kModeProviders{"Clipboard", "Emoji", "Stickers", "Symbols"};
  // Files scope kind chips: the daemon's kind word ("" = all) and the label key under launcher.files.kinds.
  constexpr std::array<std::pair<std::string_view, std::string_view>, 9> kFileKinds{{
      {"", "all"}, {"folder", "folder"}, {"pdf", "pdf"}, {"image", "image"}, {"video", "video"},
      {"audio", "audio"}, {"doc", "doc"}, {"sheet", "sheet"}, {"slides", "slides"},
  }};
  constexpr std::string_view kModeContextPrefix = "mode:";
  constexpr std::int32_t kCompactNavigationWidth = 680;
  constexpr std::string_view kApplicationsProviderId = "Applications";
  constexpr std::string_view kSessionProviderId = "Session";
  constexpr std::string_view kProviderOverviewProviderId = "__launcher_provider_overview__";
  // A past search among the suggestions: Enter puts its text (the id) back in the field.
  constexpr std::string_view kPastSearchProviderId = "__launcher_past_search__";
  constexpr std::string_view kForget = "forget";     // takes a suggestion off the list
  constexpr std::string_view kFavorite = "favorite"; // pins a result that is not an app
  constexpr std::string_view kProviderOverviewResultPrefix = "provider:";

  [[nodiscard]] inline bool isDescendantOf(const Node* node, const Node* ancestor) {
    if (node == nullptr || ancestor == nullptr) {
      return false;
    }
    for (const Node* current = node; current != nullptr; current = current->parent()) {
      if (current == ancestor) {
        return true;
      }
    }
    return false;
  }

  [[nodiscard]] inline std::string singleLinePreview(std::string_view text) {
    std::string preview;
    preview.reserve(text.size());
    bool lastWasSpace = false;
    for (const char c : text) {
      const bool whitespace = c == '\n' || c == '\r' || c == '\t' || c == '\f' || c == '\v';
      if (whitespace) {
        if (!lastWasSpace) {
          preview.push_back(' ');
          lastWasSpace = true;
        }
        continue;
      }
      preview.push_back(c);
      lastWasSpace = c == ' ';
    }
    return preview;
  }

  [[nodiscard]] inline bool isDetailPresentation(const LauncherResult& result) { return result.presentation == "detail"; }
  [[nodiscard]] inline bool isMediaPresentation(const LauncherResult& result) {
    return result.presentation == "sticker" || result.presentation == "file-image";
  }

  [[nodiscard]] inline std::string providerOverviewId(std::string_view prefix) {
    std::string id(kProviderOverviewResultPrefix);
    id += prefix;
    return id;
  }

  struct LauncherListStyle {
    float scale = 1.0F;
    bool showIcons = true;
    // Rulebook 9.14 pill rows: icon 24, one line, lens selection.
    bool pill = false;
    // Start sheet tiles: icon 32, two caption lines, r 8.
    bool start = false;
    // The search sheet: an accent selection, the kind at the row's end.
    bool sheet = false;
    // The actions are open: the list steps back and only the current row keeps its strength.
    bool behind = false;
    const LauncherRowControls* controls = nullptr;
    std::optional<ColorSpec> appIconColorizeTint;
  };

  [[nodiscard]] inline float launcherIconSize(const LauncherListStyle& style) {
    if (style.pill) {
      return Tokens::componentLauncherRowIcon * style.scale;
    }
    return kIconSizeDefault * style.scale;
  }

  [[nodiscard]] inline float rowGap(const LauncherListStyle& style) {
    if (style.pill) {
      return Tokens::spaceP12 * style.scale;
    }
    return Style::spaceMd * style.scale;
  }

  [[nodiscard]] inline float launcherGridIconSize(const LauncherListStyle& style) {
    return (style.start ? Tokens::componentLauncherStartTileIcon : Tokens::componentLauncherIcon) * style.scale;
  }

  [[nodiscard]] inline float stableLabelHeight(const TextMetrics& metrics) { return std::round(metrics.bottom - metrics.top); }

  [[nodiscard]] inline float launcherTextStackHeight(Renderer& renderer, const LauncherListStyle& style) {
    const float bodySize = Style::fontSizeBody * style.scale;
    float textHeight = stableLabelHeight(renderer.measureFont(bodySize, {FontWeight::SemiBold}));
    const float captionSize = Style::fontSizeCaption * style.scale;
    textHeight += stableLabelHeight(renderer.measureFont(captionSize, {FontWeight::Normal}));
    return textHeight;
  }

  [[nodiscard]] inline float launcherRowHeight(Renderer& renderer, const LauncherListStyle& style) {
    const float paddingY = Style::spaceXs * style.scale;
    const float textHeight = launcherTextStackHeight(renderer, style);
    if (!style.showIcons) {
      return std::ceil(textHeight + paddingY * 2.0F);
    }
    return std::ceil(std::max(launcherIconSize(style), textHeight) + paddingY * 2.0F);
  }

  [[nodiscard]] inline float launcherRowHeightEstimate(const LauncherListStyle& style) {
    const float paddingY = Style::spaceXs * style.scale;
    const float bodySize = Style::fontSizeBody * style.scale;
    const float captionSize = Style::fontSizeCaption * style.scale;
    const float textHeight = bodySize + captionSize;
    if (!style.showIcons) {
      return std::ceil(textHeight + paddingY * 2.0F);
    }
    return std::ceil(std::max(launcherIconSize(style), textHeight) + paddingY * 2.0F);
  }

  [[nodiscard]] inline LauncherListStyle
  launcherListStyleFrom(bool pill, bool start, const ConfigService* config, float scale) {
    LauncherListStyle style{
        .scale = scale, .pill = pill || start, .start = start, .sheet = pill && !start, .appIconColorizeTint = std::nullopt
    };
    if (config != nullptr) {
      const auto& launcher = launcherSettings(config->config());
      style.showIcons = launcher.showIcons;
      style.appIconColorizeTint = effectiveAppIconTint(config->config());
    }
    return style;
  }

  // Rulebook 11: the current item after key navigation shows the lens plus the 2 px accent ring. The ring sits on the
  // lens edge, not 2 px out: the scrolled grid and list clip their items at the viewport (deviations.md).
  class KeyFocusRing {
  public:
    void attach(Node& host) {
      auto node = std::make_unique<Flex>();
      node->setParticipatesInLayout(false);
      node->setBorder(focusRingColorSpec(), Style::focusRingWidth);
      node->setVisible(false);
      m_ring = static_cast<Flex*>(host.addChild(std::move(node)));
    }
    void sync(bool selected) { m_ring->setVisible(selected && InputDispatcher::focusVisible()); }
    void place(const Flex& shape) {
      m_ring->setPosition(shape.x(), shape.y());
      m_ring->setSize(shape.width(), shape.height());
      m_ring->setRadius(shape.radius());
    }

  private:
    Flex* m_ring = nullptr;
  };

  class LauncherResultRow final : public Node {
  public:
    LauncherResultRow(LauncherListStyle style)
        : m_style(style) {
      const float iconSize = launcherIconSize(m_style);
      const float gap = rowGap(m_style);
      const float paddingV = m_style.pill ? 0.0F : Style::spaceXs * m_style.scale;
      auto row = ui::row(
          {.out = &m_row,
           .align = FlexAlign::Center,
           .gap = gap,
           .paddingV = paddingV,
           .paddingH = (m_style.pill ? Tokens::spaceP12 : Style::spaceSm) * m_style.scale,
           .radius = m_style.pill ? Style::scaledRadius(Tokens::componentLauncherRowRadius, m_style.scale) : Style::scaledRadiusMd(m_style.scale)}
      );
      addChild(std::move(row));
      m_focusRing.attach(*this);

      m_row->addChild(
          ui::label({
              .out = &m_badgeLabel,
              .fontSize = iconSize,
              .color = colorSpecFromRole(ColorRole::Label1),
              .visible = false,
          })
      );

      // The box keeps the titles on one edge: a symbol is smaller than an app icon.
      m_row->addChild(
          ui::row(
              {.out = &m_iconBox, .align = FlexAlign::Center, .justify = FlexJustify::Center},
              ui::image({
                  .out = &m_image,
                  .width = iconSize,
                  .height = iconSize,
                  .visible = false,
              }),
              ui::glyph({
                  .out = &m_glyph,
                  .glyphSize = m_style.sheet ? iconSize * kSheetSymbolShare : iconSize,
                  .color = colorSpecFromRole(ColorRole::Label1),
                  .visible = false,
              }),
              ui::label({
                  .out = &m_avatarInitial,
                  .fontSize = std::round(iconSize * 0.45F),
                  .fontWeight = FontWeight::SemiBold,
                  .color = colorSpecFromRole(ColorRole::OnAccent),
                  .visible = false,
              })
          )
      );

      m_image->setAsyncReadyCallback([this] {
        if (!m_style.showIcons
            || m_badgeVisible
            || m_iconPath.empty()
            || m_image == nullptr
            || m_glyph == nullptr
            || !m_image->hasImage()) {
          return;
        }
        m_image->setVisible(true);
        m_glyph->setVisible(false);
        showAvatar(false);
      });

      m_row->addChild(
          ui::column(
              {
                  .out = &m_textCol,
                  .align = FlexAlign::Start,
                  .gap = 0.0F,
                  .flexGrow = 1.0F,
              },
              ui::label({
                  .out = &m_title,
                  .fontSize = Style::fontSizeBody * m_style.scale,
                  .fontWeight = m_style.pill ? FontWeight::Normal : FontWeight::SemiBold,
                  .color = colorSpecFromRole(ColorRole::Label1),
                  .maxLines = 1,
                  .baselineMode = LabelBaselineMode::TextFixedHeight,
              }),
              ui::label({
                  .out = &m_subtitle,
                  .fontSize = Style::fontSizeCaption * m_style.scale,
                  .color = colorSpecFromRole(ColorRole::Label2),
                  .maxLines = 1,
                  .baselineMode = LabelBaselineMode::TextFixedHeight,
              })
          )
      );

      m_row->addChild(
          ui::glyph({
              .out = &m_originGlyph,
              .glyph = "package",
              .glyphSize = Style::fontSizeBody * m_style.scale,
              .color = colorSpecFromRole(ColorRole::Label2),
              .visible = false,
          })
      );

      m_row->addChild(
          ui::glyph({
              .out = &m_pinnedGlyph,
              .glyph = "pin-filled",
              .glyphSize = Style::fontSizeBody * m_style.scale,
              .color = colorSpecFromRole(ColorRole::Label2),
              .visible = false,
          })
      );

      m_row->addChild(
          ui::label({
              .out = &m_openHint,
              .text = i18n::tr("launcher.pill.open-hint"),
              .fontSize = Style::fontSizeCaption * m_style.scale,
              .color = colorSpecFromRole(ColorRole::Label2),
              .maxLines = 1,
              .visible = false,
              .participatesInLayout = false,
          })
      );
      if (m_style.pill) {
        // Title, then the kind after g 8 on the same line.
        m_textCol->setDirection(FlexDirection::Horizontal);
        m_textCol->setAlign(FlexAlign::Center);
        m_textCol->setGap(Tokens::spaceP8 * m_style.scale);
        if (m_style.sheet) {
          m_textCol->setJustify(FlexJustify::SpaceBetween);
        }
      }
    }

    void setListStyle(LauncherListStyle style) { m_style = style; }
    void setReorderTarget(bool target) { m_reorderTarget = target; }

    // A clipboard image thumbnail is a 32 square cover crop (launcher-media.html); other rows show a 24 icon.
    [[nodiscard]] float leadingSize() const {
      return m_thumbnail ? Tokens::spaceP32 * m_style.scale : launcherIconSize(m_style);
    }

    void bind(Renderer& renderer, const LauncherResult& result, std::size_t index, float width, float height,
              bool selected, bool hovered) {
      m_selected = selected;
      m_index = index;
      auto& accessible = accessibleState();
      accessible.role = AccessibleRole::ListItem;
      accessible.name = result.title;
      accessible.description = result.subtitle;
      accessible.selected = selected;
      accessible.actionName = "activate";
      m_hovered = hovered;
      m_iconPath = result.iconPath;
      m_avatarColor = result.avatarColor;
      m_fallbackGlyph = result.glyphName.empty() ? "app-window" : result.glyphName;
      m_thumbnail = result.presentation == "clipboard-image";
      m_image->setFit(m_thumbnail ? ImageFit::Cover : ImageFit::Contain);
      m_image->setRadius(m_thumbnail ? Style::scaledRadius(Tokens::radiusR8, m_style.scale) : 0.0F);
      const float iconSize = leadingSize();
      m_iconTargetSize = static_cast<int>(std::round(iconSize));
      m_badgeVisible = !result.badge.empty();
      m_rowHeight = height;

      setSize(width, height);
      m_row->setFrameSize(width, height);

      m_badgeLabel->setVisible(false);
      m_badgeLabel->setParticipatesInLayout(false);
      m_image->setVisible(false);
      m_glyph->setVisible(false);

      m_answer = m_style.sheet && isAnswerRow(result);
      const bool showAppIcon = m_style.showIcons && !m_badgeVisible && !m_answer;
      m_iconBox->setMinWidth(iconSize);
      m_iconBox->setMinHeight(iconSize);
      m_iconBox->setVisible(showAppIcon);
      m_iconBox->setParticipatesInLayout(showAppIcon);
      const bool showLeadingVisual = m_badgeVisible || showAppIcon;
      if (m_badgeVisible) {
        m_badgeLabel->setText(singleLinePreview(result.badge));
        m_badgeLabel->setSize(iconSize, iconSize);
        m_badgeLabel->setVisible(true);
        m_badgeLabel->setParticipatesInLayout(true);
        m_image->clear(renderer);
      } else if (showAppIcon) {
        if (!m_iconPath.empty()) {
          const bool ready = refreshAsyncIcon(renderer);
          m_image->setVisible(ready);
          m_glyph->setGlyph(m_fallbackGlyph);
          m_glyph->setVisible(!ready);
        } else {
          m_image->clear(renderer);
          m_glyph->setGlyph(m_fallbackGlyph);
          m_glyph->setVisible(true);
        }
      } else {
        m_image->clear(renderer);
      }
      if (m_avatarColor != 0) {
        m_image->setRadius(iconSize * 0.5F);
        m_avatarInitial->setText(result.avatarInitial);
        showAvatar(showAppIcon && !m_image->visible());
      } else {
        showAvatar(false);
      }

      const float gap = rowGap(m_style);
      const float horizontalPad = (m_style.pill ? Tokens::spaceP12 : Style::spaceSm) * m_style.scale * 2.0F;
      const bool showOpenHint = false; // direction C: the preview pane holds Open
      m_openHint->setVisible(showOpenHint);
      m_openHint->setParticipatesInLayout(showOpenHint);
      const float leadingWidth = showLeadingVisual ? iconSize + gap : 0.0F;
      const float pinnedWidth = result.pinned ? Style::fontSizeBody * m_style.scale + gap : 0.0F;
      m_pinnedGlyph->setGlyphSize(Style::fontSizeBody * m_style.scale);
      m_pinnedGlyph->setVisible(result.pinned);
      m_pinnedGlyph->setParticipatesInLayout(result.pinned);
      const bool hasOrigin = !result.originGlyph.empty();
      if (hasOrigin) {
        m_originGlyph->setGlyph(result.originGlyph);
      }
      m_originGlyph->setGlyphSize(Style::fontSizeBody * m_style.scale);
      m_originGlyph->setVisible(hasOrigin);
      m_originGlyph->setParticipatesInLayout(hasOrigin);
      const float originWidth = hasOrigin ? Style::fontSizeBody * m_style.scale + gap : 0.0F;
      const float hintWidth = showOpenHint ? m_openHint->width() + gap : 0.0F;
      const float controlWidth = bindControl(renderer, result.control);
      const float textWidth = std::max(
          0.0F, width - leadingWidth - pinnedWidth - originWidth - hintWidth - horizontalPad
              - (controlWidth > 0.0F ? controlWidth + gap : 0.0F)
      );
      // The row's title is "= 48"; the card shows the answer alone.
      m_title->setText(singleLinePreview(m_answer && result.title.starts_with("= ") ? result.title.substr(2) : result.title));
      m_title->setFontSize((m_answer ? Tokens::typeTitle1.size : Style::fontSizeBody) * m_style.scale);
      m_title->setFontWeight(m_answer ? FontWeight::SemiBold : m_style.pill ? FontWeight::Normal : FontWeight::SemiBold);
      m_title->setMaxWidth(textWidth);

      // surfaces.html: a pill row names an app's kind, not its generic name.
      const std::string subtitle =
          m_style.pill && result.providerId == kApplicationsProviderId ? i18n::tr("launcher.top-hit.application") : result.subtitle;
      // Clipboard rows put the subtitle under the title (row_tall); other pill rows put it after the title.
      const bool twoLine = m_answer || (m_style.pill && isTwoLineRow(result));
      // The kind at the row's end makes room for the open actions; a second line needs none.
      const bool showSubtitle = (!m_style.behind || twoLine) && !subtitle.empty();
      if (m_style.pill) {
        m_textCol->setDirection(twoLine ? FlexDirection::Vertical : FlexDirection::Horizontal);
        m_textCol->setAlign(twoLine && !m_answer ? FlexAlign::Start : FlexAlign::Center);
        m_textCol->setGap(m_answer ? Tokens::spaceP4 * m_style.scale : twoLine ? 0.0F : Tokens::spaceP8 * m_style.scale);
        // A control takes the row's end, so the kind follows the title.
        m_textCol->setJustify(
            m_answer                                            ? FlexJustify::Center
            : m_style.sheet && !result.control.has_value() ? FlexJustify::SpaceBetween
                                                           : FlexJustify::Start
        );
      }
      if (!showSubtitle) {
        m_subtitle->setVisible(false);
        m_subtitle->setText("");
      } else {
        m_subtitle->setVisible(true);
        m_subtitle->setText(singleLinePreview(subtitle));
        // A pill row puts the kind after the title on one line; the title keeps its width first.
        m_subtitle->setMaxWidth(
            m_style.pill && !twoLine ? std::max(0.0F, textWidth - m_title->width() - Tokens::spaceP8 * m_style.scale)
                                     : textWidth
        );
      }

      applyVisualState();
    }

    bool refreshAsyncIcon(Renderer& renderer) {
      if (!m_style.showIcons || m_badgeVisible || m_iconPath.empty()) {
        m_image->setVisible(false);
        m_glyph->setVisible(false);
        return false;
      }

      m_image->setAppIconColorization(m_style.appIconColorizeTint);

      const bool ready =
          m_image->load(renderer, m_iconPath, {.targetSize = m_iconTargetSize, .mipmap = true}) == ImageLoad::Ready;

      m_image->setSize(leadingSize(), leadingSize());
      m_image->setVisible(ready);
      m_glyph->setGlyph(m_fallbackGlyph);
      m_glyph->setVisible(!ready);
      showAvatar(!ready && m_avatarColor != 0);
      return ready;
    }

  protected:
    void doLayout(Renderer& renderer) override {
      if (m_style.showIcons && !m_badgeVisible && !m_iconPath.empty()) {
        (void)refreshAsyncIcon(renderer);
      }
      Node::doLayout(renderer);
      m_focusRing.place(*m_row);
    }

  private:
    // The initial on the person's colour, in place of the symbol.
    void showAvatar(bool shown) {
      m_avatarInitial->setVisible(shown);
      m_avatarInitial->setParticipatesInLayout(shown);
      m_iconBox->setRadius(shown ? leadingSize() * 0.5F : 0.0F);
      m_iconBox->setFill(shown ? fixedColorSpec(rgbaHex(m_avatarColor)) : clearColorSpec());
      if (shown) {
        m_glyph->setVisible(false);
      }
    }

    void applyVisualState() {
      m_focusRing.sync(m_selected && !m_style.sheet); // the accent fill already shows the current row
      m_row->setOpacity(m_style.behind && !m_selected ? kBehindOpacity : 1.0F);
      if (m_style.sheet && m_selected && !m_style.behind) {
        const ColorSpec text = colorSpecFromRole(ColorRole::OnAccent);
        const ColorSpec quiet = colorSpecFromRole(ColorRole::OnAccent, 0.82F);
        m_row->setFill(colorSpecFromRole(ColorRole::Accent));
        m_row->clearBorder();
        m_badgeLabel->setColor(text);
        m_glyph->setColor(text);
        m_title->setColor(text);
        m_subtitle->setColor(quiet);
        m_pinnedGlyph->setColor(quiet);
        m_originGlyph->setColor(quiet);
        colorControl(true);
        return;
      }
      colorControl(m_selected && !m_style.pill);
      if (m_style.pill) {
        // Rulebook 9.14: the current row is the lens; text keeps its label colours.
        m_row->setFill(
            m_selected ? colorSpecFromRole(m_style.behind ? ColorRole::Fill2 : ColorRole::Lens)
                       : (m_answer || (m_hovered && !m_style.behind) ? colorSpecFromRole(ColorRole::Fill1) : clearColorSpec())
        );
        m_row->clearBorder();
        const ColorSpec label1 = colorSpecFromRole(ColorRole::Label1);
        const ColorSpec label2 = colorSpecFromRole(ColorRole::Label2);
        m_badgeLabel->setColor(label1);
        m_glyph->setColor(m_style.sheet ? label2 : label1);
        m_title->setColor(label1);
        m_subtitle->setColor(label2);
        m_pinnedGlyph->setColor(label2);
        m_originGlyph->setColor(label2);
        return;
      }
      if (m_selected) {
        m_row->setFill(colorSpecFromRole(ColorRole::Accent));
      } else if (m_hovered) {
        m_row->setFill(colorSpecFromRole(ColorRole::Fill3));
      } else {
        m_row->setFill(clearColorSpec());
      }
      if (m_reorderTarget) {
        m_row->setBorder(colorSpecFromRole(ColorRole::Accent), Style::focusRingWidth);
      } else {
        m_row->clearBorder();
      }

      const auto activeRole = m_selected ? ColorRole::OnAccent : ColorRole::Label1;
      const bool active = m_selected || m_hovered;
      const ColorSpec foreground = colorSpecFromRole(active ? activeRole : ColorRole::Label1);
      const ColorSpec mutedForeground =
          active ? colorSpecFromRole(activeRole, 0.7F) : colorSpecFromRole(ColorRole::Label2);
      m_badgeLabel->setColor(foreground);
      m_glyph->setColor(foreground);
      m_title->setColor(foreground);
      m_subtitle->setColor(mutedForeground);
      m_pinnedGlyph->setColor(mutedForeground);
      m_originGlyph->setColor(mutedForeground);
    }

    // The nodes of a switch, a level, a choice and a progress; most rows never need them.
    struct Control {
      Flex* box = nullptr;
      ProgressBar* progress = nullptr;
      Glyph* less = nullptr;
      Slider* slider = nullptr;
      Glyph* more = nullptr;
      Label* text = nullptr;
      Toggle* toggle = nullptr;
      Glyph* chevron = nullptr;
    };

    void createControl() {
      const float scale = m_style.scale;
      const auto chevron = [scale](Glyph** out, bool forward) {
        return ui::glyph({.out = out, .glyph = forward != Style::rtl() ? "chevron-right" : "chevron-left",
                          .glyphSize = Tokens::sizeSymbolInline * scale});
      };
      auto box = ui::row({.out = &m_control.box, .align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale});
      box->addChild(chevron(&m_control.less, false));
      box->addChild(ui::progressBar({
          .out = &m_control.progress,
          .radius = Style::sliderTrackHeight * scale / 2.0F,
          .width = Style::sliderDefaultWidth * scale,
          .height = Style::sliderTrackHeight * scale,
      }));
      box->addChild(ui::slider({
          .out = &m_control.slider,
          .trackHeight = Style::sliderTrackHeight * scale,
          .thumbSize = Style::sliderThumbSize * scale,
          .controlHeight = Tokens::componentRangeHit * scale,
          .width = Style::sliderDefaultWidth * scale,
          .height = Tokens::componentRangeHit * scale,
          .onValueChanged = [this](double value) {
            if (!m_binding && m_style.controls != nullptr) {
              m_style.controls->move(m_index, value);
            }
          },
          .onDragEnd = [this] {
            if (m_style.controls != nullptr) {
              m_style.controls->settle(m_index);
            }
          },
      }));
      // The search field keeps the keyboard; Enter on the row starts the level.
      m_control.slider->inputArea()->setFocusable(false);
      box->addChild(chevron(&m_control.more, true));
      box->addChild(ui::label({.out = &m_control.text, .fontSize = Style::fontSizeCaption * scale, .maxLines = 1,
                               .ellipsize = TextEllipsize::End}));
      box->addChild(ui::toggle({.out = &m_control.toggle, .scale = scale}));
      m_control.toggle->setHitTestVisible(false); // a click on the row flips it
      box->addChild(chevron(&m_control.chevron, true));
      m_row->addChild(std::move(box));
    }

    // Returns the width the control takes.
    float bindControl(Renderer& renderer, const std::optional<LauncherControl>& control) {
      const bool shown = control.has_value() && !m_style.behind;
      if (m_control.box == nullptr) {
        if (!shown) {
          return 0.0F;
        }
        createControl();
      }
      const auto show = [](Node* node, bool visible) {
        node->setVisible(visible);
        node->setParticipatesInLayout(visible);
      };
      show(m_control.box, shown);
      if (!shown) {
        m_boundIndex.reset();
        return 0.0F;
      }
      using Kind = LauncherControl::Kind;
      const bool level = control->kind == Kind::Level;
      show(m_control.toggle, control->kind == Kind::Switch);
      show(m_control.slider, level);
      const bool progress = control->kind == Kind::Progress;
      show(m_control.progress, progress);
      m_control.progress->setProgress(static_cast<float>(control->value));
      show(m_control.less, level && control->adjusting);
      show(m_control.more, level && control->adjusting);
      show(m_control.chevron, control->kind == Kind::Choice);
      show(m_control.text, control->kind != Kind::Switch);
      m_control.text->setText(singleLinePreview(control->text));
      // "9%" and "62%" keep the bar in its place.
      m_control.text->setMinWidth(level || progress ? Tokens::sizeControlXl * m_style.scale : 0.0F);
      m_control.text->setMaxWidth(Style::sliderDefaultWidth * m_style.scale);
      m_control.text->setTextAlign(TextAlign::End);
      m_binding = true;
      if (level) {
        m_control.slider->setRange(control->minValue, control->maxValue);
        m_control.slider->setStep(control->step);
        m_control.slider->setValue(control->value);
      } else if (control->kind == Kind::Switch) {
        // A recycled row shows another result's switch: only the same result animates.
        if (m_boundIndex == m_index) {
          m_control.toggle->setChecked(control->on);
        } else {
          m_control.toggle->setCheckedImmediate(control->on);
        }
      }
      m_binding = false;
      m_boundIndex = m_index;
      return m_control.box->measure(renderer, {}).width;
    }

    // On the accent row the control turns on_accent.
    void colorControl(bool onAccent) {
      if (m_control.box == nullptr) {
        return;
      }
      const ColorSpec quiet = colorSpecFromRole(onAccent ? ColorRole::OnAccent : ColorRole::Label2);
      for (Glyph* glyph : {m_control.less, m_control.more, m_control.chevron}) {
        glyph->setColor(quiet);
      }
      m_control.text->setColor(quiet);
      m_control.slider->setColors(onAccent ? ColorRole::OnAccent : ColorRole::Accent, ColorRole::Fill3);
      m_control.progress->setFill(colorSpecFromRole(onAccent ? ColorRole::OnAccent : ColorRole::Accent));
      m_control.progress->setTrack(
          onAccent ? colorSpecFromRole(ColorRole::OnAccent, 0.3F) : colorSpecFromRole(ColorRole::Fill3)
      );
      m_control.toggle->setColors(
          onAccent ? Toggle::Colors{ColorRole::Fill3, ColorRole::OnAccent, ColorRole::OnAccent, ColorRole::Accent}
                   : Toggle::Colors{ColorRole::Fill2, ColorRole::Accent, ColorRole::OnAccent, ColorRole::OnAccent}
      );
    }

    LauncherListStyle m_style{};
    Control m_control;
    std::size_t m_index = 0;
    std::optional<std::size_t> m_boundIndex;
    bool m_binding = false;
    Label* m_openHint = nullptr;
    float m_rowHeight = 0.0F;
    bool m_selected = false;
    bool m_hovered = false;
    Flex* m_row = nullptr;
    KeyFocusRing m_focusRing;
    Label* m_avatarInitial = nullptr;
    std::uint32_t m_avatarColor = 0;
    Label* m_badgeLabel = nullptr;
    Flex* m_iconBox = nullptr;
    Image* m_image = nullptr;
    Glyph* m_glyph = nullptr;
    Flex* m_textCol = nullptr;
    Label* m_title = nullptr;
    Label* m_subtitle = nullptr;
    Glyph* m_pinnedGlyph = nullptr;
    Glyph* m_originGlyph = nullptr;
    std::string m_iconPath;
    std::string m_fallbackGlyph;
    int m_iconTargetSize = 0;
    bool m_answer = false;
    bool m_thumbnail = false;
    bool m_badgeVisible = false;
    bool m_reorderTarget = false;
  };

  class LauncherAppGridTile final : public Node {
  public:
    LauncherAppGridTile(LauncherListStyle style)
        : m_style(style) {
      // Start tiles: p 8, icon 32, g 8, two 16 caption lines fill the 80 tile.
      const float gap = (m_style.start ? Tokens::spaceP8 : Style::spaceXs) * m_style.scale;
      const float padding = Style::spaceSm * m_style.scale;
      const float radius = Style::scaledRadius(m_style.start ? Tokens::radiusR12 : Tokens::radiusR16, m_style.scale);
      auto col = ui::column({
          .out = &m_col,
          .align = FlexAlign::Center,
          .justify = FlexJustify::Start,
          .gap = gap,
          .paddingV = gap,
          .paddingH = m_style.start ? Tokens::spaceP4 * m_style.scale : padding,
          .radius = radius,
          .fillWidth = true,
          .fillHeight = true,
      });
      // The hovered or current tile lifts its icon (scale + halo, as the dock), no lens box (rulebook 9.14).
      const float icon = launcherGridIconSize(m_style);
      col->addChild(ui::box({
          .out = &m_glow,
          .fill = colorSpecFromRole(ColorRole::Label1, Tokens::componentLauncherHoverGlowAlpha),
          .radius = icon * 0.25F,
          .width = icon,
          .height = icon,
          .opacity = 0.0F,
          .participatesInLayout = false,
          .configure = [scale = m_style.scale](Box& box) { box.setGlow(Tokens::componentLauncherHoverGlow * scale); },
      }));
      addChild(std::move(col));
      m_focusRing.attach(*this);

      addChild(
          ui::glyph({
              .out = &m_pinnedGlyph,
              .glyph = "pin-filled",
              .glyphSize = Style::fontSizeBody * m_style.scale,
              .color = colorSpecFromRole(ColorRole::Label2),
              .visible = false,
              .participatesInLayout = false,
          })
      );

      addChild(
          ui::glyph({
              .out = &m_originGlyph,
              .glyph = "package",
              .glyphSize = Style::fontSizeBody * m_style.scale,
              .color = colorSpecFromRole(ColorRole::Label2),
              .visible = false,
              .participatesInLayout = false,
          })
      );

      m_col->addChild(
          ui::box({
              .out = &m_badgeHost,
              .fill = clearColorSpec(),
              .width = launcherGridIconSize(m_style),
              .height = launcherGridIconSize(m_style),
              .visible = false,
              .participatesInLayout = false,
          })
      );
      m_badgeHost->addChild(
          ui::label({
              .out = &m_badgeLabel,
              .baselineMode = LabelBaselineMode::InkCentered,
              .participatesInLayout = false,
          })
      );

      m_col->addChild(
          ui::image({
              .out = &m_image,
              .visible = false,
          })
      );

      m_col->addChild(
          ui::glyph({
              .out = &m_glyph,
              .glyphSize = launcherGridIconSize(m_style),
              .color = colorSpecFromRole(ColorRole::Label1),
              .visible = false,
          })
      );

      m_image->setAsyncReadyCallback([this] {
        if (!m_style.showIcons
            || m_badgeVisible
            || m_iconPath.empty()
            || m_image == nullptr
            || m_glyph == nullptr
            || !m_image->hasImage()) {
          return;
        }
        m_image->setVisible(true);
        m_glyph->setVisible(false);
      });

      m_col->addChild(
          ui::label({
              .out = &m_title,
              .fontSize = Style::fontSizeCaption * m_style.scale,
              .fontWeight = FontWeight::Normal,
              .color = colorSpecFromRole(ColorRole::Label1),
              .maxLines = m_style.start ? 2 : 1,
              .ellipsize = TextEllipsize::End,
              .configure = [](Label& label) { label.setTextAlign(TextAlign::Center); },
          })
      );
    }

    void setListStyle(LauncherListStyle style) { m_style = style; }
    void setReorderTarget(bool target) { m_reorderTarget = target; }

    void
    bind(Renderer& renderer, const LauncherResult& result, float width, float height, bool selected, bool hovered) {
      m_selected = selected;
      auto& accessible = accessibleState();
      accessible.role = AccessibleRole::ListItem;
      accessible.name = result.title;
      accessible.description = result.subtitle;
      accessible.selected = selected;
      accessible.actionName = "activate";
      m_hovered = hovered;
      m_iconPath = result.iconPath;
      m_fallbackGlyph = result.glyphName.empty() ? "app-window" : result.glyphName;
      const float iconSize = launcherGridIconSize(m_style);
      m_iconTargetSize = static_cast<int>(std::round(iconSize));
      m_badgeVisible = !result.badge.empty();

      setSize(width, height);
      m_col->setSize(width, height);
      // A recycled tile shows its new item at rest at once; the same item eases.
      if (result.id != m_boundId) {
        m_boundId = result.id;
        setLift(selected || hovered, false);
      }
      m_isAppIcon = !result.desktopEntryPath.empty();

      const float pinSize = Style::fontSizeBody * m_style.scale;
      const float padding = Style::spaceSm * m_style.scale;
      m_pinnedGlyph->setGlyphSize(pinSize);
      m_pinnedGlyph->setVisible(result.pinned && selected);
      m_pinnedGlyph->setPosition(Style::rtl() ? padding : width - padding - pinSize, padding);
      m_pinnedGlyph->setFrameSize(pinSize, pinSize);
      const bool hasOrigin = !result.originGlyph.empty();
      if (hasOrigin) {
        m_originGlyph->setGlyph(result.originGlyph);
      }
      m_originGlyph->setGlyphSize(pinSize);
      m_originGlyph->setVisible(hasOrigin);
      m_originGlyph->setPosition(Style::rtl() ? padding : width - padding - pinSize, height - padding - pinSize);
      m_originGlyph->setFrameSize(pinSize, pinSize);

      m_image->setVisible(false);
      m_image->setParticipatesInLayout(false);
      m_glyph->setVisible(false);
      m_glyph->setParticipatesInLayout(false);
      m_badgeHost->setVisible(m_badgeVisible);
      m_badgeHost->setParticipatesInLayout(m_badgeVisible);

      if (m_badgeVisible) {
        m_image->clear(renderer);
        m_badgeHost->setFrameSize(iconSize, iconSize);
        m_badgeLabel->setText(singleLinePreview(result.badge));
        m_badgeLabel->setFontSize(iconSize * 0.8F);
        m_badgeLabel->setMaxWidth(iconSize);
        m_badgeLabel->measure(renderer);
        m_badgeLabel->setPosition(
            (iconSize - m_badgeLabel->width()) * 0.5F, (iconSize - m_badgeLabel->height()) * 0.5F
        );
      } else if (m_style.showIcons) {
        m_image->setParticipatesInLayout(true);
        m_glyph->setParticipatesInLayout(true);
        m_image->setSize(iconSize, iconSize);
        m_glyph->setGlyphSize(iconSize);
        if (!m_iconPath.empty()) {
          const bool ready = refreshAsyncIcon(renderer);
          m_image->setVisible(ready);
          m_glyph->setGlyph(m_fallbackGlyph);
          m_glyph->setVisible(!ready);
        } else {
          m_image->clear(renderer);
          m_glyph->setGlyph(m_fallbackGlyph);
          m_glyph->setVisible(true);
        }
      } else {
        m_image->clear(renderer);
      }

      const float horizontalPad = (m_style.start ? Tokens::spaceP4 : Style::spaceSm) * m_style.scale * 2.0F;
      const float textWidth = std::max(0.0F, width - horizontalPad);
      m_title->setText(singleLinePreview(result.title));
      m_title->setMaxWidth(textWidth);

      applyVisualState();
    }

    bool refreshAsyncIcon(Renderer& renderer) {
      if (!m_style.showIcons || m_badgeVisible || m_iconPath.empty()) {
        m_image->setVisible(false);
        m_glyph->setVisible(false);
        return false;
      }

      m_image->setAppIconColorization(m_isAppIcon ? m_style.appIconColorizeTint : std::nullopt);

      const bool ready =
          m_image->load(renderer, m_iconPath, {.targetSize = m_iconTargetSize, .mipmap = true}) == ImageLoad::Ready;

      const float iconSize = launcherGridIconSize(m_style);
      m_image->setSize(iconSize, iconSize);
      m_image->setVisible(ready);
      m_glyph->setGlyph(m_fallbackGlyph);
      m_glyph->setVisible(!ready);
      return ready;
    }

  protected:
    void doLayout(Renderer& renderer) override {
      m_col->setSize(width(), height());
      if (m_style.showIcons && !m_badgeVisible && !m_iconPath.empty()) {
        (void)refreshAsyncIcon(renderer);
      }
      m_image->setScale(1.0F);
      m_glyph->setScale(1.0F);
      Node::doLayout(renderer);
      Node* icon = m_image->participatesInLayout() && m_image->visible() ? static_cast<Node*>(m_image) : m_glyph;
      m_iconX = icon->x();
      m_iconY = icon->y();
      applyLift(m_lift);
      m_focusRing.place(*m_col);
    }

  private:
    // t 0 rest, 1 lifted: the icon scales about its centre and the halo fades in under it.
    void applyLift(float t) {
      m_lift = t;
      const float icon = launcherGridIconSize(m_style);
      const float scale = 1.0F + (Tokens::componentLauncherHoverScale - 1.0F) * t;
      const float shift = icon * (scale - 1.0F) * 0.5F;
      for (Node* node : {static_cast<Node*>(m_image), static_cast<Node*>(m_glyph), static_cast<Node*>(m_glow)}) {
        node->setScale(scale);
        node->setPosition(m_iconX - shift, m_iconY - shift);
      }
      m_glow->setOpacity(t);
    }

    void setLift(bool on, bool animate) {
      const float target = on ? 1.0F : 0.0F;
      if (target == m_liftTarget && (animate || m_lift == target)) {
        return;
      }
      m_liftTarget = target;
      AnimationManager* animations = animationManager();
      if (m_liftAnim != 0 && animations != nullptr) {
        animations->cancel(m_liftAnim);
        m_liftAnim = 0;
      }
      if (!animate || animations == nullptr) {
        applyLift(target);
        return;
      }
      m_liftAnim = animations->animateSpring(
          m_lift, target, Style::spring(Tokens::springSnap), [this](float t) { applyLift(t); }, [this] { m_liftAnim = 0; },
          this
      );
    }

    void applyVisualState() {
      m_focusRing.sync(m_selected);
      setLift(m_selected || m_hovered, true);
      m_col->setFill(clearColorSpec());
      if (m_reorderTarget) {
        m_col->setBorder(colorSpecFromRole(ColorRole::Accent), Style::focusRingWidth);
      } else {
        m_col->clearBorder();
      }

      const bool active = m_selected || m_hovered;
      const ColorSpec foreground = colorSpecFromRole(ColorRole::Label1);
      m_badgeLabel->setColor(foreground);
      m_glyph->setColor(foreground);
      m_title->setColor(foreground);
      m_pinnedGlyph->setColor(
          active ? colorSpecFromRole(ColorRole::Label1, 0.7F) : colorSpecFromRole(ColorRole::Label2)
      );
      m_originGlyph->setColor(
          active ? colorSpecFromRole(ColorRole::Label1, 0.7F) : colorSpecFromRole(ColorRole::Label2)
      );
    }

    LauncherListStyle m_style{};
    bool m_selected = false;
    bool m_hovered = false;
    Box* m_glow = nullptr;
    std::string m_boundId;
    float m_iconX = 0.0F;
    float m_iconY = 0.0F;
    float m_lift = 0.0F;
    float m_liftTarget = 0.0F;
    std::uint32_t m_liftAnim = 0;
    Flex* m_col = nullptr;
    KeyFocusRing m_focusRing;
    Box* m_badgeHost = nullptr;
    Label* m_badgeLabel = nullptr;
    Image* m_image = nullptr;
    Glyph* m_glyph = nullptr;
    Glyph* m_pinnedGlyph = nullptr;
    Glyph* m_originGlyph = nullptr;
    Label* m_title = nullptr;
    std::string m_iconPath;
    std::string m_fallbackGlyph;
    int m_iconTargetSize = 0;
    bool m_badgeVisible = false;
    bool m_isAppIcon = false;
    bool m_reorderTarget = false;
  };

  struct LauncherSectionRowData {
    enum class Kind : std::uint8_t { Header, Applications };

    Kind kind = Kind::Header;
    std::string label;
    std::string emptyMessage;
    std::string glyphName;
    std::array<std::size_t, kMaxSectionColumns> resultIndices{};
    std::size_t resultCount = 0;
  };

  class LauncherSectionRow final : public Node {
  public:
    using SelectCallback = std::function<void(std::size_t)>;
    using ActivateCallback = std::function<void(std::size_t)>;
    using SecondaryActivateCallback = std::function<void(std::size_t, float, float)>;

    LauncherSectionRow(
        LauncherListStyle style, SelectCallback onSelect, ActivateCallback onActivate,
        SecondaryActivateCallback onSecondaryActivate
    )
        : m_style(style), m_onSelect(std::move(onSelect)),
          m_onActivate(std::move(onActivate)), m_onSecondaryActivate(std::move(onSecondaryActivate)) {
      auto header = ui::row({
          .out = &m_header,
          .align = FlexAlign::Center,
          .gap = Style::spaceSm * m_style.scale,
          .paddingH = Style::spaceXs * m_style.scale,
      });
      header->addChild(
          ui::glyph({
              .out = &m_headerGlyph,
              .glyphSize = Style::fontSizeTitle * m_style.scale,
              .color = colorSpecFromRole(ColorRole::AccentText),
          })
      );
      header->addChild(
          ui::label({
              .out = &m_headerLabel,
              .fontSize = Style::fontSizeBody * m_style.scale,
              .fontWeight = FontWeight::SemiBold,
              .color = colorSpecFromRole(ColorRole::Label1),
              .maxLines = 1,
              .ellipsize = TextEllipsize::End,
          })
      );
      addChild(std::move(header));

      for (std::size_t slot = 0; slot < kMaxSectionColumns; ++slot) {
        auto area = std::make_unique<InputArea>();
        area->setAcceptedButtons(InputArea::buttonMask({BTN_LEFT, BTN_RIGHT}));
        area->setCursorShape(CursorShape::Pointer);
        area->setOnEnter([this](const InputArea::PointerData&) { markLayoutDirty(); });
        area->setOnLeave([this] { markLayoutDirty(); });
        area->setOnPress([this, slot](const InputArea::PointerData& data) {
          if (!m_boundResultIndices[slot].has_value()) {
            return;
          }
          const std::size_t resultIndex = *m_boundResultIndices[slot];
          if (data.button == BTN_LEFT) {
            if (data.pressed) {
              if (m_onSelect) {
                m_onSelect(resultIndex);
              }
            } else if (m_onActivate) {
              m_onActivate(resultIndex);
            }
          } else if (data.button == BTN_RIGHT && data.pressed) {
            if (m_onSelect) {
              m_onSelect(resultIndex);
            }
            if (m_onSecondaryActivate) {
              m_onSecondaryActivate(resultIndex, data.sceneX, data.sceneY);
            }
          }
        });
        area->setTooltipProvider([this, slot] -> TooltipContent {
          if (m_results == nullptr || !m_boundResultIndices[slot].has_value()) {
            return {};
          }
          const std::size_t resultIndex = *m_boundResultIndices[slot];
          if (resultIndex >= m_results->size() || (*m_results)[resultIndex].origin.empty()) {
            return {};
          }
          return (*m_results)[resultIndex].origin;
        });

        auto tile = std::make_unique<LauncherAppGridTile>(m_style);
        m_tiles[slot] = tile.get();
        area->addChild(std::move(tile));
        auto listRow = std::make_unique<LauncherResultRow>(m_style);
        listRow->setVisible(false);
        m_listRows[slot] = listRow.get();
        auto emojiCell = ui::row({
            .out = &m_emojiCells[slot],
            .align = FlexAlign::Center,
            .justify = FlexJustify::Center,
            .radius = Style::scaledRadius(Tokens::radiusR16, m_style.scale),
            .visible = false,
        });
        emojiCell->addChild(ui::label({
            .out = &m_emojiLabels[slot],
            .fontSize = Tokens::componentLauncherEmoji * m_style.scale,
            .color = colorSpecFromRole(ColorRole::Label1),
            .maxLines = 1,
        }));
        emojiCell->addChild(ui::image({
            .out = &m_cellImages[slot],
            .visible = false,
            .participatesInLayout = false,
            .configure = [this](Image& image) { image.setRadius(Style::scaledRadius(Tokens::radiusR8, m_style.scale)); },
        }));
        area->addChild(std::move(emojiCell));
        area->addChild(std::move(listRow));
        m_areas[slot] = static_cast<InputArea*>(addChild(std::move(area)));
      }
    }

    void setListStyle(LauncherListStyle style) { m_style = style; }
    void setGridView(bool gridView) { m_gridView = gridView; }
    void setCellGrid(CellGrid grid) { m_cellGrid = grid; }
    void setPillStyle(bool pill) {
      if (m_pillStyle == pill) {
        return;
      }
      m_pillStyle = pill;
      // Rulebook 9.14 header: footnote label_3 at inset 20 (the list sits at inset 8).
      m_header->setPadding(0.0F, (pill ? Tokens::spaceP12 : Style::spaceXs) * m_style.scale);
      m_headerLabel->setFontSize((pill ? Style::fontSizeCaption : Style::fontSizeBody) * m_style.scale);
      m_headerLabel->setFontWeight(pill ? FontWeight::Normal : FontWeight::SemiBold);
      m_headerLabel->setColor(colorSpecFromRole(pill ? ColorRole::Label3 : ColorRole::Label1));
    }

    void bind(
        const LauncherSectionRowData& row, const std::vector<LauncherResult>& results,
        std::optional<std::size_t> selectedResultIndex, float width, float height
    ) {
      m_results = &results;
      m_selectedResultIndex = selectedResultIndex;
      setSize(width, height);

      const bool headerVisible = row.kind == LauncherSectionRowData::Kind::Header;
      m_header->setVisible(headerVisible);
      m_header->setPosition(0.0F, 0.0F);
      m_header->setFrameSize(width, height);
      if (headerVisible) {
        if (!row.glyphName.empty()) {
          m_headerGlyph->setGlyph(row.glyphName);
        }
        const bool empty = !row.emptyMessage.empty();
        m_header->setJustify(empty ? FlexJustify::Center : FlexJustify::Start);
        m_headerGlyph->setVisible(empty || !row.glyphName.empty());
        m_headerGlyph->setParticipatesInLayout(empty || !row.glyphName.empty());
        m_headerGlyph->setGlyphSize((empty ? Tokens::componentLauncherRowIcon : Style::fontSizeTitle) * m_style.scale);
        m_headerGlyph->setColor(colorSpecFromRole(empty ? ColorRole::Label2 : ColorRole::AccentText));
        if (empty) {
          m_headerGlyph->setGlyph("mood-smile");
          m_headerLabel->setFontSize(Tokens::typeBody.size * m_style.scale);
          m_headerLabel->setColor(colorSpecFromRole(ColorRole::Label1));
        } else {
          m_headerLabel->setFontSize((m_pillStyle ? Style::fontSizeCaption : Style::fontSizeBody) * m_style.scale);
          m_headerLabel->setColor(colorSpecFromRole(m_pillStyle ? ColorRole::Label3 : ColorRole::Label1));
        }
        m_headerLabel->setText(empty ? row.emptyMessage : row.label);
        m_headerLabel->setMaxWidth(std::max(0.0F, width - Style::controlHeight * m_style.scale));
      }

      const bool cells = m_cellGrid != CellGrid::None;
      const std::size_t columns = cells ? cellColumns(m_cellGrid) : (m_gridView ? kAppGridColumns : 1);
      const bool emoji = m_cellGrid == CellGrid::Emoji;
      const float gap = emoji ? Tokens::spaceP4 * m_style.scale
                              : (m_gridView && !cells ? Style::spaceSm * m_style.scale : 0.0F);
      const float side = emoji ? Tokens::spaceP12 * m_style.scale : 0.0F;
      const auto columnCount = static_cast<float>(columns);
      const float cellWidth =
          std::max(0.0F, (width - 2.0F * side - static_cast<float>(columns - 1) * gap) / columnCount);
      for (std::size_t slot = 0; slot < kMaxSectionColumns; ++slot) {
        const bool active = !headerVisible && slot < row.resultCount && row.resultIndices[slot] < results.size();
        m_boundResultIndices[slot] = active ? std::optional<std::size_t>(row.resultIndices[slot]) : std::nullopt;
        m_areas[slot]->setVisible(active);
        m_tiles[slot]->setVisible(active && m_gridView && !cells);
        m_listRows[slot]->setVisible(active && !m_gridView && !cells);
        m_emojiCells[slot]->setVisible(active && cells);
        m_emojiLabels[slot]->setVisible(m_cellGrid == CellGrid::Emoji);
        m_cellImages[slot]->setVisible(false);
        if (!active) {
          continue;
        }
        const std::size_t visualSlot = Style::rtl() ? columns - 1 - slot : slot;
        m_areas[slot]->setPosition(side + static_cast<float>(visualSlot) * (cellWidth + gap), 0.0F);
        m_areas[slot]->setFrameSize(cellWidth, height);
        m_tiles[slot]->setPosition(0.0F, 0.0F);
        m_tiles[slot]->setSize(cellWidth, height);
        m_listRows[slot]->setPosition(0.0F, 0.0F);
        m_listRows[slot]->setSize(cellWidth, height);
        // An emoji row holds the row gap: the cell sits centred in it.
        const float rowGap = emoji ? gap : 0.0F;
        m_emojiCells[slot]->setPosition(0.0F, rowGap / 2.0F);
        m_emojiCells[slot]->setFrameSize(cellWidth, height - rowGap);
        const float inset = Tokens::spaceP4 * m_style.scale;
        m_cellImages[slot]->setPosition(inset, inset);
        const float insets = 2.0F * inset;
        m_cellImages[slot]->setSize(std::max(0.0F, cellWidth - insets), std::max(0.0F, height - insets));
      }
    }

  protected:
    void doLayout(Renderer& renderer) override {
      if (m_header->visible()) {
        m_header->layout(renderer);
        return;
      }
      if (m_results == nullptr) {
        return;
      }
      for (std::size_t slot = 0; slot < kMaxSectionColumns; ++slot) {
        if (!m_boundResultIndices[slot].has_value()) {
          continue;
        }
        const std::size_t resultIndex = *m_boundResultIndices[slot];
        if (resultIndex >= m_results->size()) {
          continue;
        }
        if (m_cellGrid != CellGrid::None) {
          const bool selected = m_selectedResultIndex == resultIndex;
          const LauncherResult& result = (*m_results)[resultIndex];
          m_emojiLabels[slot]->setText(result.badge);
          if (m_cellGrid != CellGrid::Emoji && !result.iconPath.empty()) {
            Image& image = *m_cellImages[slot];
            image.setFit(m_cellGrid == CellGrid::Sticker ? ImageFit::Contain : ImageFit::Cover);
            const int target = static_cast<int>(std::round(std::max(image.width(), image.height())));
            image.setVisible(
                image.load(renderer, result.iconPath, {.targetSize = target, .mipmap = true}) == ImageLoad::Ready
            );
          }
          m_emojiCells[slot]->setFill(
              selected ? colorSpecFromRole(ColorRole::Lens)
                       : (m_areas[slot]->hovered() ? colorSpecFromRole(ColorRole::Fill1) : clearColorSpec())
          );
        } else if (m_gridView) {
          m_tiles[slot]->setListStyle(m_style);
          m_tiles[slot]->bind(
              renderer, (*m_results)[resultIndex], m_areas[slot]->width(), m_areas[slot]->height(),
              m_selectedResultIndex == resultIndex, m_areas[slot]->hovered()
          );
        } else {
          m_listRows[slot]->setListStyle(m_style);
          m_listRows[slot]->bind(
              renderer, (*m_results)[resultIndex], resultIndex, m_areas[slot]->width(), m_areas[slot]->height(),
              m_selectedResultIndex == resultIndex, m_areas[slot]->hovered()
          );
        }
        m_areas[slot]->layout(renderer);
      }
    }

  public:
    // The cell showing result `resultIndex`; nullptr when this row does not show it.
    [[nodiscard]] const Node* nodeForResult(std::size_t resultIndex) const {
      for (std::size_t slot = 0; slot < kMaxSectionColumns; ++slot) {
        if (m_boundResultIndices[slot] == resultIndex && m_areas[slot] != nullptr) {
          return m_areas[slot];
        }
      }
      return nullptr;
    }

  private:
    LauncherListStyle m_style{};
    bool m_pillStyle = false;
    Flex* m_header = nullptr;
    Glyph* m_headerGlyph = nullptr;
    Label* m_headerLabel = nullptr;
    CellGrid m_cellGrid = CellGrid::None;
    std::array<Image*, kMaxSectionColumns> m_cellImages{};
    std::array<InputArea*, kMaxSectionColumns> m_areas{};
    std::array<LauncherAppGridTile*, kMaxSectionColumns> m_tiles{};
    std::array<LauncherResultRow*, kMaxSectionColumns> m_listRows{};
    std::array<Flex*, kMaxSectionColumns> m_emojiCells{};
    std::array<Label*, kMaxSectionColumns> m_emojiLabels{};
    std::array<std::optional<std::size_t>, kMaxSectionColumns> m_boundResultIndices{};
    const std::vector<LauncherResult>* m_results = nullptr;
    std::optional<std::size_t> m_selectedResultIndex;
    SelectCallback m_onSelect;
    ActivateCallback m_onActivate;
    SecondaryActivateCallback m_onSecondaryActivate;
    bool m_gridView = false;
  };


  // The section cell that shows result `resultIndex` among the rows under `root`.
  inline const Node* sectionCellForResult(const Node& root, std::size_t resultIndex) {
    if (const auto* row = dynamic_cast<const LauncherSectionRow*>(&root); row != nullptr && row->visible()) {
      return row->nodeForResult(resultIndex);
    }
    for (const auto& child : root.children()) {
      if (const Node* cell = sectionCellForResult(*child, resultIndex); cell != nullptr) {
        return cell;
      }
    }
    return nullptr;
  }

} // namespace launcher_detail
