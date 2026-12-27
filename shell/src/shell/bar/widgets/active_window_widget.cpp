#include "shell/bar/widgets/active_window_widget.h"

#include "config/app_icon_settings.h"

#include "compositors/compositor_platform.h"
#include "config/config_service.h"
#include "i18n/i18n.h"
#include "render/animation/animation_manager.h"
#include "render/animation/motion_service.h"
#include "render/scene/input_area.h"
#include "render/scene/node.h"
#include "shell/bar/bar_symbol_margin.h"
#include "app_catalog/app_identity.h"
#include "app_catalog/desktop_entry.h"
#include "app_catalog/internal_app_metadata.h"
#include "ui/app_icon_colorization.h"
#include "ui/builders.h"
#include "ui/controls/flex.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "util/string_utils.h"

#include <algorithm>
#include <cmath>
#include <string_view>

ActiveWindowWidget::ActiveWindowWidget(ConfigService& config, CompositorPlatform& platform, Options options)
    : m_config(config), m_platform(platform), m_maxWidth(static_cast<float>(options.maxWidth)),
      m_minWidth(static_cast<float>(options.minWidth)), m_iconSize(static_cast<float>(options.iconSize)),
      m_titleScrollMode(options.titleScrollMode), m_displayMode(options.displayMode),
      m_showEmptyLabel(options.showEmptyLabel), m_iconGap(options.iconGap), m_appName(options.appName),
      m_leadingInset(options.leadingInset) {}

ActiveWindowWidget::~ActiveWindowWidget() {
  if (m_animations != nullptr) {
    m_animations->cancelForOwner(this);
    m_animations->cancelForOwner(&m_contentFade);
  }
}

void ActiveWindowWidget::addMenuChevron() {
  m_area->addChild(ui::glyph({
      .out = &m_chevron,
      .glyph = "chevron-down",
      .glyphSize = Tokens::sizeSymbolInline * m_contentScale,
      .color = widgetForegroundOr(colorSpecFromRole(ColorRole::Label1)),
  }));
}

void ActiveWindowWidget::create() {
  buildDesktopIconIndex();
  auto rootNode = ui::inputArea({});
  rootNode->setOnEnter([this](const InputArea::PointerData&) {
    applyTitleScrollMode(m_title != nullptr && m_title->visible());
    requestUpdate();
  });
  rootNode->setOnLeave([this] {
    applyTitleScrollMode(m_title != nullptr && m_title->visible());
    requestUpdate();
  });
  m_area = rootNode.get();

  rootNode->addChild(
      ui::image({
          .out = &m_icon,
          .fit = ImageFit::Contain,
          .radius = Tokens::radiusR8,
          .width = m_iconSize * m_contentScale,
          .height = m_iconSize * m_contentScale,
      })
  );

  rootNode->addChild(
      ui::label({
          .out = &m_title,
          .fontSize = Style::fontSizeBody * fontScale(),
          .fontWeight = labelFontWeight(),
          .fontFamily = labelFontFamily(),
          .color = widgetForegroundOr(colorSpecFromRole(ColorRole::Label1)),
          .maxWidth = m_maxWidth * m_contentScale,
          .maxLines = 1,
          .autoScroll = false,
      })
  );

  m_appIconColorizeConn = shellAppIconColorizationChanged().connect([this] {
    m_iconColorizeRefreshPending = true;
    requestUpdate();
  });

  setRoot(std::move(rootNode));
}

void ActiveWindowWidget::doLayout(Renderer& renderer, float containerWidth, float containerHeight) {
  auto* rootNode = root();
  if (rootNode == nullptr || m_icon == nullptr || m_title == nullptr) {
    return;
  }
  syncState(renderer);

  if (!rootNode->visible() || !rootNode->participatesInLayout()) {
    return;
  }
  m_vertical = containerHeight > containerWidth;
  if (m_collapsing) {
    rootNode->setOpacity(collapseOpacity());
    rootNode->setClipChildren(true);
    rootNode->setSize(m_shownWidth, rootNode->height());
    return;
  }
  rootNode->setOpacity(1.0F);

  const bool showingEmptyPlaceholder = m_lastEmptyState && m_showEmptyLabel;
  const bool isVertical = containerHeight > containerWidth;
  const float iconSize = m_iconSize * m_contentScale;
  const float available = m_maxWidth * m_contentScale;
  const float maxLength = m_widthLimit > 0.0F ? std::min(m_widthLimit, available) : available;
  const float minLength = std::clamp(m_minWidth * m_contentScale, 0.0F, maxLength);
  m_icon->setSize(iconSize, iconSize);

  m_title->setColor(widgetForegroundOr(colorSpecFromRole(ColorRole::Label1)));

  if (isVertical && !showingEmptyPlaceholder) {
    m_title->setVisible(false);
    if (m_chevron != nullptr) {
      m_chevron->setVisible(false);
    }
    applyTitleScrollMode(false);
    m_icon->setVisible(true);
    m_icon->setPosition(0.0F, 0.0F);
    rootNode->setSize(m_icon->width(), m_icon->height());
  } else {
    const bool showIcon =
        !showingEmptyPlaceholder && m_displayMode != ActiveWindowDisplayMode::TextOnly && !m_lastIconPath.empty();
    const bool showTitle =
        showingEmptyPlaceholder || (m_displayMode != ActiveWindowDisplayMode::IconOnly && !m_lastTitle.empty());
    m_icon->setVisible(showIcon);
    m_title->setVisible(showTitle);
    applyTitleScrollMode(showTitle);
    float tail = 0.0F;
    if (m_chevron != nullptr) {
      m_chevron->setColor(widgetForegroundOr(colorSpecFromRole(ColorRole::Label1)));
      m_chevron->measure(renderer);
      // The pill ends its inset after the drawn arrow, not after the arrow's box.
      const auto blank = bar_symbol_margin::blank(
          m_chevron->width(), bar_symbol_margin::drawn(renderer, m_chevron->codepoint(), m_chevron->fontSize()),
          renderer.renderScale()
      );
      tail = m_chevron->width() - blank.right + Style::spaceXs * m_contentScale;
      m_chevron->setVisible(showTitle && maxLength > iconSize + m_iconGap + 2.0F * tail);
      if (!m_chevron->visible()) {
        tail = 0.0F;
      }
    }
    const float spacing = showIcon && showTitle ? m_iconGap : 0.0F;
    const float iconWidth = showIcon ? m_icon->width() : 0.0F;
    const float labelMaxWidth = showTitle ? std::max(0.0F, maxLength - iconWidth - spacing - tail) : 0.0F;
    m_title->setMaxWidth(labelMaxWidth);
    m_title->measure(renderer);

    const float iconHeight = showIcon ? m_icon->height() : 0.0F;
    const float titleHeight = showTitle ? m_title->height() : 0.0F;
    const float contentHeight = std::max(iconHeight, titleHeight);
    const float iconY = showIcon ? std::round((contentHeight - m_icon->height()) * 0.5F) : 0.0F;
    const float labelY = std::round((contentHeight - m_title->height()) * 0.5F);

    const float lead = m_leadingInset + m_contentShift;
    m_icon->setPosition(lead, iconY);
    m_title->setPosition(lead + (showIcon ? m_icon->width() + spacing : 0.0F), labelY);

    const float contentWidth = showTitle ? m_title->x() + m_title->width() - lead : iconWidth;
    if (m_chevron != nullptr && m_chevron->visible()) {
      m_chevron->setPosition(lead + contentWidth + Style::spaceXs * m_contentScale,
                             std::round((contentHeight - m_chevron->height()) * 0.5F));
    }
    const float target = std::clamp(contentWidth + tail, minLength, maxLength) + m_leadingInset;
    const auto [gapsShown, gapsHidden] = gapsBeside();
    m_targetContent = target;
    if (m_animations == nullptr || (m_shownWidth <= 0.0F && !m_fromHidden && m_widthAnimId == 0)) {
      m_shownWidth = target;
    } else if (fadesInPlace()) {
      m_shownWidth = target;
      if (std::exchange(m_fromHidden, false)) {
        layoutBoundsNode()->setOpacity(0.0F);
        fadePresence(true);
      }
    } else if (m_fromHidden) {
      m_fromHidden = false;
      morphWidth(gapsHidden, target + gapsShown);
    } else if (m_widthAnimId != 0) {
      if (target + gapsShown != m_targetWidth) {
        morphWidth(m_shownWidth, target + gapsShown);
      }
    } else if (target != m_shownWidth) {
      morphWidth(m_shownWidth + gapsShown, target + gapsShown);
    }
    if (m_widthAnimId == 0) {
      m_shownWidth = target;
    }
    rootNode->setClipChildren(m_widthAnimId != 0);
    rootNode->setSize(m_shownWidth, contentHeight);
  }
}

void ActiveWindowWidget::doUpdate(Renderer& renderer) { syncState(renderer); }

void ActiveWindowWidget::syncWidgetVisibility(bool showWidget) {
  Node* rootNode = root();
  if (rootNode == nullptr) {
    return;
  }
  if (showWidget && m_collapsing) {
    m_collapsing = false;
    if (m_presenceAnimId != 0) {
      fadePresence(true);
    }
    return;
  }
  if (!showWidget && m_collapsing) {
    return;
  }
  if (!showWidget && m_animations != nullptr && !m_vertical && rootNode->visible() && rootNode->width() > 0.0F) {
    if (fadesInPlace()) {
      m_collapsing = true;
      m_collapseFrom = m_shownWidth;
      fadePresence(false);
      return;
    }
    const auto [gapsShown, gapsHidden] = gapsBeside();
    m_collapsing = true;
    m_collapseFrom = m_widthAnimId != 0 ? m_shownWidth : rootNode->width() + gapsShown;
    morphWidth(m_collapseFrom, gapsHidden);
    return;
  }
  if (rootNode->visible() != showWidget || rootNode->participatesInLayout() != showWidget) {
    rootNode->setVisible(showWidget);
    rootNode->setParticipatesInLayout(showWidget);
    if (showWidget) {
      m_fromHidden = m_animations != nullptr && !m_vertical;
    } else {
      rootNode->setSize(0.0F, 0.0F);
      m_shownWidth = 0.0F;
    }
  } else if (!showWidget && (rootNode->width() > 0.0F || rootNode->height() > 0.0F)) {
    rootNode->setSize(0.0F, 0.0F);
  }
}

std::pair<float, float> ActiveWindowWidget::gapsBeside() const {
  Node* bounds = layoutBoundsNode();
  const auto* section = bounds != nullptr ? dynamic_cast<const Flex*>(bounds->parent()) : nullptr;
  if (section == nullptr) {
    return {0.0F, 0.0F};
  }
  bool before = false;
  bool after = false;
  bool seen = false;
  for (const auto& child : section->children()) {
    if (child.get() == bounds) {
      seen = true;
    } else if (child->visible() && child->participatesInLayout()) {
      (seen ? after : before) = true;
    }
  }
  const float gap = section->gap();
  return {gap * static_cast<float>(int(before) + int(after)), before && after ? gap : 0.0F};
}

void ActiveWindowWidget::setGapExcluded(bool excluded) {
  Node* bounds = layoutBoundsNode();
  auto* section = bounds != nullptr ? dynamic_cast<Flex*>(bounds->parent()) : nullptr;
  if (section == nullptr || m_gapExcluded == excluded) {
    return;
  }
  section->setChildGapExcluded(bounds, excluded);
  m_gapExcluded = excluded;
  // Without its gap the widget starts one gap earlier; the content moves by that gap so it does not jump.
  bool before = false;
  for (const auto& child : section->children()) {
    if (child.get() == bounds) {
      break;
    }
    before = before || (child->visible() && child->participatesInLayout());
  }
  const float shift = excluded && before ? section->gap() : 0.0F;
  const float delta = shift - m_contentShift;
  m_contentShift = shift;
  if (delta != 0.0F && m_icon != nullptr && m_title != nullptr) {
    m_icon->setPosition(m_icon->x() + delta, m_icon->y());
    m_title->setPosition(m_title->x() + delta, m_title->y());
    if (m_chevron != nullptr) {
      m_chevron->setPosition(m_chevron->x() + delta, m_chevron->y());
    }
  }
}

float ActiveWindowWidget::collapseOpacity() const noexcept {
  return m_collapseFrom > 0.0F ? std::clamp(m_shownWidth / m_collapseFrom, 0.0F, 1.0F) : 0.0F;
}

bool ActiveWindowWidget::fadesInPlace() const noexcept {
  const auto& motion = MotionService::instance();
  return motion.enabled() && motion.reduced() && m_widthAnimId == 0;
}

void ActiveWindowWidget::fadePresence(bool in) {
  m_presenceAnimId = m_animations->driveReveal(
      m_presenceAnimId, layoutBoundsNode()->opacity(), in, Style::spring(Tokens::springFollow), root()->width(),
      [this](float v) {
        layoutBoundsNode()->setOpacity(MotionService::instance().reveal(v).opacity);
        resizeLaidOut(root()->width(), root()->height()); // the bar fades the island along
      },
      [this] {
        m_presenceAnimId = 0;
        if (m_collapsing) {
          finishMorph();
        }
      },
      this
  );
  requestFrameTick();
}

void ActiveWindowWidget::morphWidth(float fromExtent, float toExtent) {
  setGapExcluded(true);
  m_targetWidth = toExtent;
  m_widthAnimId = m_animations->drive(
      m_widthAnimId, fromExtent, toExtent, Style::spring(Tokens::springFollow),
      [this](float w) {
        m_shownWidth = std::max(0.0F, w);
        Node* rootNode = root();
        if (m_collapsing) {
          rootNode->setOpacity(collapseOpacity());
        }
        resizeLaidOut(m_shownWidth, rootNode->height());
      },
      [this] { finishMorph(); }, this, 0.0F, Unit::Px, true
  );
  if (m_widthAnimId == 0) {
    finishMorph();
  }
  requestFrameTick();
}

void ActiveWindowWidget::finishMorph() {
  m_widthAnimId = 0;
  setGapExcluded(false);
  if (m_collapsing) {
    m_collapsing = false;
    if (Node* rootNode = root(); rootNode != nullptr) {
      rootNode->setVisible(false);
      rootNode->setParticipatesInLayout(false);
      rootNode->setSize(0.0F, 0.0F);
      rootNode->setOpacity(1.0F);
      layoutBoundsNode()->setOpacity(1.0F);
    }
    m_shownWidth = 0.0F;
  } else {
    m_shownWidth = m_targetContent;
  }
  if (Node* bounds = layoutBoundsNode(); bounds != nullptr) {
    bounds->markLayoutDirty();
  }
  requestUpdate();
}

void ActiveWindowWidget::applyTitleScrollMode(bool titleVisible) {
  if (m_title == nullptr) {
    return;
  }

  const bool shouldScroll = titleVisible
      && (m_titleScrollMode == ActiveWindowTitleScrollMode::Always
          || (m_titleScrollMode == ActiveWindowTitleScrollMode::OnHover && m_area != nullptr && m_area->hovered()));
  m_title->setAutoScroll(shouldScroll);
  m_title->setAutoScrollOnlyWhenHovered(false);
}

void ActiveWindowWidget::syncState(Renderer& renderer) {
  if (m_icon == nullptr || m_title == nullptr) {
    return;
  }

  const auto desktopVersion = desktopEntriesVersion();
  const bool desktopEntriesChanged = desktopVersion != m_desktopEntriesVersion;
  if (desktopEntriesChanged) {
    buildDesktopIconIndex();
  }

  const auto current = m_platform.activeToplevel();

  std::string identifier;
  std::string title;
  std::string windowTitle;
  std::string appId;
  bool emptyState = false;

  if (!current.has_value()) {
    identifier = {};
    title = m_showEmptyLabel ? i18n::tr("bar.widgets.active-window.no-active-window") : std::string{};
    appId = {};
    emptyState = true;
  } else {
    identifier = current->identifier;
    title = StringUtils::windowTitleSingleLine(current->title);
    windowTitle = title;
    appId = current->appId;
    if (m_appName) {
      title = app_identity::resolveRunningDesktopEntry(appId, windowDesktopEntries()).name;
    }
    if (title.empty()) {
      title = appId;
    }
  }

  // An app-name label may be cut, so its tooltip gives the whole name and the window title; one line when the title
  // already names the app. A title label may ellipsize too.
  const std::string tooltipText = emptyState ? std::string{}
      : !m_appName || windowTitle.empty()    ? title
      : windowTitle.contains(title)          ? windowTitle
                                             : title + "\n" + windowTitle;

  const bool showWidget = !emptyState || m_showEmptyLabel;
  syncWidgetVisibility(showWidget);
  if (!showWidget) {
    if (!m_iconColorizeRefreshPending && !desktopEntriesChanged && emptyState == m_lastEmptyState) {
      return;
    }
    m_iconColorizeRefreshPending = false;
    m_lastIdentifier = std::move(identifier);
    m_lastTitle = {};
    m_lastAppId = {};
    m_lastEmptyState = emptyState;
    m_lastIconPath = {};
    m_lastTooltipTitle.clear();
    if (m_area != nullptr) {
      m_area->clearTooltip();
    }
    if (m_icon != nullptr && !m_collapsing) {
      m_icon->clear(renderer);
    }
    return;
  }

  if (!m_iconColorizeRefreshPending
      && !desktopEntriesChanged
      && identifier == m_lastIdentifier
      && title == m_lastTitle
      && appId == m_lastAppId
      && emptyState == m_lastEmptyState
      && tooltipText == m_lastTooltipTitle) {
    return;
  }
  m_iconColorizeRefreshPending = false;

  m_lastIdentifier = std::move(identifier);
  m_lastTitle = title;
  m_lastAppId = appId;
  m_lastEmptyState = emptyState;

  if (tooltipText != m_lastTooltipTitle) {
    m_lastTooltipTitle = tooltipText;
    if (m_area != nullptr) {
      if (tooltipText.empty()) {
        m_area->clearTooltip();
      } else {
        m_area->setTooltip(tooltipText);
      }
    }
  }

  std::string iconPath = emptyState ? std::string{} : resolveIconPath(appId);

  // A new window's title and icon fade in while the width springs, so the text never pops in under the clip.
  const bool swapping = m_animations != nullptr && m_shownWidth > 0.0F && !m_collapsing && m_title->text() != m_lastTitle;
  m_title->setText(m_lastTitle);
  if (swapping) {
    m_animations->cancelForOwner(&m_contentFade);
    m_contentFade = 0.0F;
    m_title->setOpacity(0.0F);
    m_icon->setOpacity(0.0F);
    m_animations->animateSpring(
        0.0F, 1.0F, Style::spring(MotionService::instance().reduced() ? Tokens::springFade : Tokens::springFollow),
        [this](float v) {
          m_contentFade = v;
          m_title->setOpacity(v);
          m_icon->setOpacity(v);
          requestRedraw();
        },
        {}, &m_contentFade
    );
    requestFrameTick();
  }
  m_title->setColor(widgetForegroundOr(colorSpecFromRole(ColorRole::Label1)));
  m_title->setVisible(!m_lastTitle.empty());
  applyTitleScrollMode(m_title->visible());
  m_title->measure(renderer);

  m_icon->setAppIconColorization(effectiveShellAppIconColorizationTint(m_config.config().shell));
  if (iconPath != m_lastIconPath) {
    m_lastIconPath = iconPath;
    if (!m_lastIconPath.empty()) {
      m_icon->load(renderer, m_lastIconPath, {.targetSize = static_cast<int>(std::round(48.0F * m_contentScale)), .mipmap = true});
    } else {
      m_icon->clear(renderer);
    }
  }
}

std::string ActiveWindowWidget::resolveIconPath(const std::string& appId) {
  if (appId.empty()) {
    return {};
  }

  if (const auto internal = internal_apps::metadataForAppId(appId); internal.has_value()) {
    return internal->iconPath;
  }

  if (const auto entry = app_identity::findDesktopEntry(appId, windowDesktopEntries());
      entry.has_value() && !entry->icon.empty()) {
    const int iconTargetSize = static_cast<int>(std::round(48.0F * m_contentScale));
    const std::string& resolved = m_iconResolver.resolve(entry->icon, iconTargetSize);
    if (!resolved.empty()) {
      return resolved;
    }
  }

  const int iconTargetSize = static_cast<int>(std::round(48.0F * m_contentScale));
  auto resolveByName = [this, iconTargetSize](const std::string& name) -> std::string {
    if (name.empty()) {
      return {};
    }
    return m_iconResolver.resolve(name, iconTargetSize);
  };

  if (auto it = m_appIcons.find(appId); it != m_appIcons.end()) {
    const auto path = resolveByName(it->second);
    if (!path.empty()) {
      return path;
    }
  }

  const std::string appIdLower = StringUtils::toLower(appId);
  if (auto it = m_appIcons.find(appIdLower); it != m_appIcons.end()) {
    const auto path = resolveByName(it->second);
    if (!path.empty()) {
      return path;
    }
  }

  if (const auto slash = appId.find_last_of('/'); slash != std::string::npos && slash + 1 < appId.size()) {
    const std::string tail = appId.substr(slash + 1);
    if (auto it = m_appIcons.find(tail); it != m_appIcons.end()) {
      const auto path = resolveByName(it->second);
      if (!path.empty()) {
        return path;
      }
    }
  }

  return resolveByName(appId);
}

void ActiveWindowWidget::buildDesktopIconIndex() {
  m_appIcons.clear();
  auto addIndexKey = [this](std::string_view key, const std::string& icon) {
    if (key.empty() || icon.empty()) {
      return;
    }
    m_appIcons.try_emplace(std::string{key}, icon);
    m_appIcons.try_emplace(StringUtils::toLower(key), icon);
  };

  const auto& entries = desktopEntries();
  for (const auto& entry : entries) {
    if (entry.id.empty() || entry.icon.empty()) {
      continue;
    }

    addIndexKey(entry.id, entry.icon);
    if (const auto dot = entry.id.rfind('.'); dot != std::string::npos && dot + 1 < entry.id.size()) {
      addIndexKey(entry.id.substr(dot + 1), entry.icon);
    }
    // Common packaging suffixes in desktop IDs (e.g. vesktop-bin.desktop).
    if (const auto dash = entry.id.rfind('-'); dash != std::string::npos && dash + 1 < entry.id.size()) {
      const std::string suffix = entry.id.substr(dash + 1);
      if (suffix == "bin" || suffix == "desktop") {
        addIndexKey(entry.id.substr(0, dash), entry.icon);
      }
    }
    if (!entry.startupWmClass.empty()) {
      addIndexKey(entry.startupWmClass, entry.icon);
    }
  }
  m_desktopEntriesVersion = desktopEntriesVersion();
}
