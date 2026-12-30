#pragma once

#include "core/timer_manager.h"
#include "render/animation/animation_manager.h"
#include "render/core/shared_texture_cache.h"
#include "shell/auth/clock_view.h"
#include "shell/desktop/clock_model.h"
#include "shell/desktop/desktop_widget.h"
#include "widgets/widget_grid.h"
#include "ui/controls/focus_ring.h"

#include <cstdint>
#include <memory>
#include <optional>

class ConfigService;
class InputArea;

// The free footprint of a clock on `grid`: its box at its size with the widest time of day and date.
[[nodiscard]] desktop_widgets::GridSpan clockFootprint(
    Renderer& renderer, const desktop_clock::Settings& settings, bool hour24, const desktop_widgets::GridSpec& grid
);

// The desktop's clock: digits as glass on the wallpaper with the date beside them, and no frame. It redraws once a
// minute and keeps no timer while it is not shown.
class DesktopGlassClock final : public DesktopWidget, public GlassClock {
public:
  DesktopGlassClock(desktop_clock::Settings settings, const ConfigService* config);
  ~DesktopGlassClock() override;

  void create() override;
  void layout(Renderer& renderer) override;
  void setShown(bool shown) override;
  // Keeps the shown picture and no timer; the time is right again after it.
  void setPaused(bool paused);
  // A gallery preview: the clock shows the gallery's sample time and keeps no timer.
  void showSample() noexcept { m_sample = true; }

  // The logical size of its output, and its box on it.
  void setPlace(float screenWidth, float screenHeight, const desktop_widgets::WidgetBox& box);
  // The wallpaper as its output shows it, for the halo round the letters; empty when unknown.
  void setBackdropLuma(LumaGrid luma);
  [[nodiscard]] const desktop_clock::Settings& settings() const noexcept { return m_settings; }
  // The shown clock stays until the new one is drawn.
  void setSettings(desktop_clock::Settings settings);

  [[nodiscard]] float clockGlassOpacity() const noexcept override { return 1.0F; }
  [[nodiscard]] float clockGlassFrost() const noexcept override { return static_cast<float>(m_settings.frost) / 100.0F; }
  [[nodiscard]] GlassCoverage clockGlassMask(Renderer& renderer) const override;
  [[nodiscard]] GlassShape clockGlassShape(const GlassCoverage& mask) const override;
  [[nodiscard]] std::string clockPlace() const override;
  [[nodiscard]] ClockFacesJob clockGlassFaces(Renderer& renderer) const override;
  void setClockGlassDrawn(bool drawn) override;
  void setClockGlassInk(glass::Ink ink, bool animate) override;

private:
  // A clock as drawn once: what it says and where.
  struct Frame {
    ClockState state;
    ClockPlacement place;
    bool operator==(const Frame&) const = default;
  };
  // A frame with its glass, both empty where no glass is wanted.
  struct Shown {
    Frame frame;
    GlassCoverage mask;
    GlassShape shape;
  };

  void doLayout(Renderer& renderer) override;
  void doUpdate(Renderer& renderer) override;

  [[nodiscard]] bool hour24() const;
  [[nodiscard]] ClockState stateNow() const;
  void build();
  // Draws `frame`'s glass off the UI thread; a frame with none is there at once.
  void draw(Renderer& renderer, const Frame& frame);
  void schedule();
  void syncAccessible();
  void syncRing();
  void updateHalo(bool animate = false);
  void open();

  bool m_sample = false;
  desktop_clock::Settings m_settings;
  const ConfigService* m_config = nullptr;

  ClockState m_state;
  std::optional<ClockPlacement> m_place;
  std::optional<Frame> m_wanted;
  std::optional<Shown> m_shown;
  // Glass is being drawn off the UI thread, one frame at a time: the newest wanted one follows when it is done.
  bool m_drawing = false;
  bool m_visible = true;
  bool m_paused = false;
  Timer m_timer;

  float m_screenWidth = 0.0F;
  float m_screenHeight = 0.0F;
  desktop_widgets::WidgetBox m_box;
  LumaGrid m_luma;
  bool m_drawn = false;
  glass::Ink m_ink = glass::Ink::White;
  glass::Ink m_dateInk = glass::Ink::White;
  // Where the digits and the date lie in the widget.
  AuthRect m_digits;
  AuthRect m_dateArea;

  Node* m_content = nullptr;
  InputArea* m_area = nullptr;
  FocusRing m_ring;
  std::optional<ClockView> m_view;

  // A second view that is never drawn: the next minute is laid out on it while the shown one stays.
  std::unique_ptr<Node> m_probeRoot;
  AnimationManager m_probeAnimations;
  mutable ClockView m_probe;

  std::shared_ptr<void> m_alive = std::make_shared<char>();
};
