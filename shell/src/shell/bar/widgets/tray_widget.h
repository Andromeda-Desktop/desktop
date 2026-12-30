#pragma once

#include "core/signal.h"
#include "dbus/tray/tray_service.h"
#include "shell/bar/widget.h"
#include "system/icon_resolver.h"
#include "tokens/tray.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

class ConfigService;
class Flex;
class Image;
class InputArea;
class Glyph;
class Box;

class TrayWidget : public Widget {
public:
  struct Options {
    std::vector<std::string> hiddenItems;
    std::vector<std::string> pinnedItems;
    bool hidePassive = true;
    bool drawerMode = true;
    // Unpinned items the bar shows beside the pinned ones before the rest fold into the drawer.
    std::size_t barSlots = 0;
    std::function<void()> itemActivated;
    std::string barPosition = "top";
    bool panelGridMode = false;
    std::size_t panelGridColumns = Tokens::componentTrayColumns;
    float inlineEntryGap = Style::spaceXs;
    bool matchAdjacentSpacing = false;
    std::optional<float> customItemSize;
    // Read by TrayDrawerPanel, not by TrayWidget: they live here so the tray widget definition owns their defaults.
    double drawerItemSize = Style::baseGlyphSize;
    bool detachedPanel = true;
  };

  TrayWidget(ConfigService& config, TrayService* tray, Options options);
  ~TrayWidget() override;

  void setHoverOverlayParent(Node* node) noexcept { m_hoverOverlayParent = node; }
  // Whether items light a cell of their own under the pointer. Call before create().
  void setHoverCells(bool on) noexcept { m_hoverCells = on; }
  void setCapsuleCross(float cross) noexcept { m_capsuleCross = cross; }
  void create() override;
  // The hover cells lie outside the widget, at the items' places on the bar.
  void placed() override { layoutHoverOverlays(); }
  [[nodiscard]] bool wantsBarHoverHighlight() const noexcept override { return false; }
  // The arrow that opens the drawer; null while nothing is folded away.
  [[nodiscard]] const Node* drawerButton() const noexcept { return m_drawerTrigger; }

private:
  struct HoverOverlayEntry {
    InputArea* area = nullptr;
    Box* box = nullptr;
    float padding = 0.0F;
  };

  void doLayout(Renderer& renderer, float containerWidth, float containerHeight) override;
  void doUpdate(Renderer& renderer) override;
  void buildDesktopIconIndex();
  [[nodiscard]] std::string resolveIconPath(const TrayItemInfo& item);
  void syncState(Renderer& renderer);
  void rebuild(Renderer& renderer);
  [[nodiscard]] std::string iconForItem(const TrayItemInfo& item) const;
  [[nodiscard]] bool isPinnedItem(const TrayItemInfo& item) const;
  [[nodiscard]] float iconLogicalSize() const;
  [[nodiscard]] bool isHiddenItem(const TrayItemInfo& item) const;
  [[nodiscard]] std::string_view drawerChevronGlyph() const;
  // Bar section gap is between capsule shells; inline tray icons share one shell, so add the
  // lateral inset that adjacent single-icon capsules would contribute between their icons.
  [[nodiscard]] float resolvedInlineEntryGap() const;
  void refreshAppIconColorization(Renderer& renderer);
  void layoutHoverOverlays();
  void clearHoverOverlays();
  [[nodiscard]] std::optional<ColorSpec> currentAppIconColorizeTint() const;

  ConfigService& m_config;
  TrayService* m_tray = nullptr;
  Flex* m_container = nullptr;
  IconResolver m_iconResolver;
  std::unordered_map<std::string, std::string> m_appIcons;
  std::unordered_map<std::string, std::string> m_preferredIconPaths;
  std::uint64_t m_desktopEntriesVersion = 0;
  std::uint64_t m_themePathIndexListener = 0;
  std::vector<TrayItemInfo> m_items;
  std::vector<std::string> m_hiddenItems;
  std::vector<std::string> m_pinnedItems;
  bool m_hidePassive = true;
  std::vector<Image*> m_loadedImages;
  std::vector<Image*> m_colorizedAppIcons;
  // Item InputAreas by tray item id, reused across rebuilds so icon updates keep hover and press capture.
  std::unordered_map<std::string, InputArea*> m_itemAreas;
  std::unordered_map<std::string, std::size_t> m_initialPixmaps;
  std::unordered_map<std::string, bool> m_preferPixmap;
  float m_contentHeight = 0.0F;
  bool m_isVertical = false;
  bool m_rebuildPending = true;
  bool m_drawerMode = false;
  std::size_t m_barSlots = 0;
  std::function<void()> m_itemActivated;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  std::string m_barPosition;
  bool m_panelGridMode = false;
  std::size_t m_panelGridColumns = 3;
  float m_inlineEntryGap = Style::spaceXs;
  bool m_matchAdjacentSpacing = false;
  std::optional<float> m_customItemSize;
  bool m_appIconColorizeDirty = false;
  // Rasterised white and tinted, so a palette or tone change recolours them without a rebuild.
  InputArea* m_drawerTrigger = nullptr;
  Glyph* m_drawerChevron = nullptr;
  Box* m_drawerLens = nullptr;
  Signal<>::ScopedConnection m_paletteConn;
  Signal<>::ScopedConnection m_appIconColorizeConn;
  Node* m_hoverOverlayParent = nullptr;
  bool m_hoverCells = true;
  std::vector<HoverOverlayEntry> m_hoverOverlays;
  float m_capsuleCross = 0.0F;
};
