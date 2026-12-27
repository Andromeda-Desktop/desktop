#pragma once

#include "core/timer_manager.h"
#include "dbus/tray/fcitx_status.h"
#include "shell/bar/widget.h"
#include "shell/bar/widget_custom_image.h"
#include "shell/keyboard_layout_label.h"

#include <memory>
#include <optional>
#include <string>

class ConfigService;
class ContextMenuPopup;
class Glyph;
class Image;
class InputArea;
class Label;
class RenderContext;
class Renderer;
class CompositorPlatform;
class TrayService;
struct wl_output;

class KeyboardLayoutWidget : public Widget {
public:
  struct Options {
    bool hideWhenSingleLayout = false;
    bool showGlyph = true;
    std::string glyph = "keyboard";
    std::string customImage;
    bool customImageColorize = false;
    bool showLabel = true;
    KeyboardLayoutDisplayMode display = KeyboardLayoutDisplayMode::Short;
  };

  KeyboardLayoutWidget(
      wl_output* output, ConfigService& configService, CompositorPlatform& platform, RenderContext* renderContext,
      const TrayService* tray, std::string barPosition, Options options
  );
  ~KeyboardLayoutWidget() override;

  void create() override;
  [[nodiscard]] bool onPointerEvent(const PointerEvent& event) override;

private:
  void onGestureDispatch(noctalia::bar::Gesture gesture, const noctalia::bar::WidgetAction& action) override;
  void doLayout(Renderer& renderer, float containerWidth, float containerHeight) override;
  void doUpdate(Renderer& renderer) override;
  void sync(Renderer& renderer);
  [[nodiscard]] std::optional<FcitxInputMethodState> inputMethodState() const;
  [[nodiscard]] std::string resolvedLayoutName() const;
  void armRefreshTick();
  void scheduleRefreshBurst();
  // The list of layouts, the current one checked.
  void openLayoutMenu(bool fromKeyboard);
  void selectLayout(const std::string& name);

  wl_output* m_output = nullptr;
  ConfigService& m_configService;
  CompositorPlatform& m_platform;
  RenderContext* m_renderContext = nullptr;
  const TrayService* m_tray = nullptr;
  KeyboardLayoutDisplayMode m_displayMode = KeyboardLayoutDisplayMode::Short;
  bool m_showGlyph = true;
  bool m_showLabel = true;
  bool m_hideWhenSingleLayout = false;
  std::string m_glyphName = "keyboard";
  std::string m_barPosition;
  WidgetCustomImage m_customImage;

  InputArea* m_area = nullptr;
  Glyph* m_glyph = nullptr;
  Image* m_image = nullptr;
  Label* m_label = nullptr;

  std::string m_lastLayoutName;
  std::string m_lastLabel;
  std::string m_pendingLayoutName;
  int m_refreshAttemptsRemaining = 0;
  Timer m_refreshTimer;
  bool m_isVertical = false;
  bool m_lastVertical = false;
  std::unique_ptr<ContextMenuPopup> m_menuPopup;
};
