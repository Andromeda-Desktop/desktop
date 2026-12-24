#pragma once

#include "shell/bar/widget.h"

#include <memory>
#include <string>
#include <vector>

class CompositorPlatform;
class ConfigService;
class Glyph;
class InputArea;
class RenderContext;
struct PointerEvent;
struct wl_output;
namespace shell::dock {
  struct DockPopup;
  struct TrashAccess;
}

// The dock's Trash as a symbol beside the Shelf, while the dock is a pill in the bar: a press opens it, files dropped on
// it move there (the bar's surface takes the drop).
class DockTrashWidget : public Widget {
public:
  DockTrashWidget(
      CompositorPlatform& platform, ConfigService& config, RenderContext& renderContext, wl_output* output,
      const shell::dock::TrashAccess& trash, std::string barPosition, std::vector<std::string> showPath
  );
  ~DockTrashWidget() override;

  void create() override;
  bool onPointerEvent(const PointerEvent& event) override;

  // Files are held over it.
  void setDropHover(bool hover);
  [[nodiscard]] const shell::dock::TrashAccess& trash() const noexcept { return m_trash; }

private:
  void doLayout(Renderer& renderer, float containerWidth, float containerHeight) override;
  void doUpdate(Renderer& renderer) override;
  void sync();
  void openMenu();

  CompositorPlatform& m_platform;
  ConfigService& m_config;
  RenderContext& m_renderContext;
  wl_output* m_output = nullptr;
  const shell::dock::TrashAccess& m_trash;
  std::string m_barPosition;
  std::vector<std::string> m_showPath; // where "Hide Trash" is saved
  InputArea* m_area = nullptr;
  Glyph* m_glyph = nullptr;
  bool m_full = false;
  bool m_dropHover = false;
  std::unique_ptr<shell::dock::DockPopup> m_menu;
  std::shared_ptr<void> m_alive = std::make_shared<int>(0);
};
