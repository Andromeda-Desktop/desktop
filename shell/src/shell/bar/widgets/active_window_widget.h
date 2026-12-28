#pragma once

#include "core/signal.h"
#include "shell/bar/widget.h"
#include "system/icon_resolver.h"
#include "ui/style.h"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>

class Image;
class Glyph;
class Label;
class Renderer;
class InputArea;
class CompositorPlatform;

enum class ActiveWindowTitleScrollMode : std::uint8_t {
  None,
  Always,
  OnHover,
};

enum class ActiveWindowDisplayMode : std::uint8_t {
  IconAndText,
  IconOnly,
  TextOnly,
};

class ConfigService;

class ActiveWindowWidget : public Widget {
public:
  struct Options {
    int minWidth = 80;
    int maxWidth = 260;
    int iconSize = static_cast<int>(Style::fontSizeBody);
    ActiveWindowTitleScrollMode titleScrollMode = ActiveWindowTitleScrollMode::None;
    ActiveWindowDisplayMode displayMode = ActiveWindowDisplayMode::IconAndText;
    bool showEmptyLabel = false;
    float iconGap = Style::spaceXs;
    bool appName = false; // show the app's desktop-entry name instead of the window title
    float leadingInset = 0.0F; // empty space before the icon that shows and hides with the widget (island group gap)
  };

  ActiveWindowWidget(ConfigService& config, CompositorPlatform& platform, Options options);
  ~ActiveWindowWidget() override;

  void create() override;
  // True when it changed: lay the widget out.
  bool setWidthLimit(float limit) { return std::exchange(m_widthLimit, limit) != limit; }

protected:
  void doLayout(Renderer& renderer, float containerWidth, float containerHeight) override;
  void doUpdate(Renderer& renderer) override;
  void addMenuChevron();

private:
  void applyTitleScrollMode(bool titleVisible);
  void syncWidgetVisibility(bool showWidget);
  void syncState(Renderer& renderer);
  // Gaps the section draws beside this widget: first while it is shown, second once it is hidden.
  [[nodiscard]] std::pair<float, float> gapsBeside() const;
  void setGapExcluded(bool excluded);
  // The widget fades with its width while it leaves.
  [[nodiscard]] float collapseOpacity() const noexcept;
  void morphWidth(float fromExtent, float toExtent);
  void finishMorph();
  // Rulebook 7.8: with reduced motion the widget takes a new width at once, fades in at its place and gives its place
  // up once it has faded out.
  [[nodiscard]] bool fadesInPlace() const noexcept;
  void fadePresence(bool in);
  [[nodiscard]] std::string resolveIconPath(const std::string& appId);
  void buildDesktopIconIndex();

  ConfigService& m_config;
  CompositorPlatform& m_platform;
  float m_maxWidth = 260.0F;
  float m_minWidth = 80.0F;
  float m_iconSize = 16.0F;
  ActiveWindowTitleScrollMode m_titleScrollMode = ActiveWindowTitleScrollMode::None;
  ActiveWindowDisplayMode m_displayMode = ActiveWindowDisplayMode::IconAndText;
  bool m_showEmptyLabel = false;
  float m_iconGap = Style::spaceXs;
  bool m_appName = false;
  float m_leadingInset = 0.0F;
  InputArea* m_area = nullptr;
  Image* m_icon = nullptr;
  Label* m_title = nullptr;
  Glyph* m_chevron = nullptr;
  float m_widthLimit = 0.0F;

  IconResolver m_iconResolver;
  std::unordered_map<std::string, std::string> m_appIcons;
  std::uint64_t m_desktopEntriesVersion = 0;

  std::string m_lastIdentifier;
  std::string m_lastTitle;
  std::string m_lastAppId;
  std::string m_lastIconPath;
  std::string m_lastTooltipTitle;
  bool m_lastEmptyState = false;
  bool m_iconColorizeRefreshPending = false;
  // While m_widthAnimId runs, the section gap is excluded and m_shownWidth is the extent (width + gaps), so
  // show, hide and title changes move the island and its neighbours on one spring.
  float m_shownWidth = 0.0F;
  float m_targetWidth = 0.0F;
  float m_targetContent = 0.0F; // width without gaps that the running spring ends at
  float m_collapseFrom = 0.0F;
  std::uint32_t m_widthAnimId = 0;
  std::uint32_t m_presenceAnimId = 0;
  bool m_collapsing = false;
  float m_contentFade = 1.0F; // owner key and value of the title and icon fade on a window change
  bool m_fromHidden = false;
  bool m_gapExcluded = false;
  float m_contentShift = 0.0F; // the gap before the widget, carried inside it while the section gap is excluded
  bool m_vertical = false;
  Signal<>::ScopedConnection m_appIconColorizeConn;
};
