#pragma once

#include "core/signal.h"
#include "tokens/range.h"
#include "ui/controls/flex.h"
#include "ui/controls/focus_ring.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <functional>
#include <optional>
#include <vector>

namespace Style {

  // Slider geometry.
  inline constexpr float sliderDefaultWidth = 180.0F;
  inline constexpr const float& sliderTrackHeight = Tokens::componentRangeTrack;
  inline constexpr const float& sliderThumbSize = Tokens::componentRangeKnob;
  inline constexpr float sliderHorizontalPadding = 2.0F;

} // namespace Style

class InputArea;
class RectNode;

// The stop of a stepped range nearest to `value`: whole steps from the minimum, and the maximum itself. Step 0: any value.
[[nodiscard]] double nearestStop(double value, double minValue, double maxValue, double step) noexcept;
// The stop `count` steps from `from`. From a maximum between two steps, the first step down is the last whole one.
[[nodiscard]] double stopsAway(double from, double count, double minValue, double step) noexcept;

class Slider : public Flex {
public:
  Slider();

  void setRange(double minValue, double maxValue);
  void setStep(double step);
  // Steps of equal ratio in place of equal size, for a range above zero: the track is logarithmic, a key press moves by
  // `ratio` times, a drag lands on the minimum times a power of it, and a value set from outside stays as it is. 0 is
  // linear.
  void setStepRatio(double ratio);
  void setValue(double value);
  void setEnabled(bool enabled);
  void setTrackHeight(float height);
  void setThumbSize(float size);
  // The thumb grows by `scale` while it is pressed.
  void setThumbPressScale(float scale);
  void setControlHeight(float height);
  // Filled: the fill spans the full height from the start edge and there is no thumb.
  void setFilled(bool filled);
  // Corner radius of the track and fill (px); 0 = half the track height (pill).
  void setTrackRadius(float radius);
  // Fill and track roles in place of the accent and stroke (filled: of the glass level, and the level has no edge).
  void setColors(ColorRole fill, ColorRole track);
  void setWheelAdjustEnabled(bool enabled);
  void setOnValueChanged(std::function<void(double)> callback);
  void setOnDragEnd(std::function<void()> callback);
  // Normalized positions; adjacent cuts that cannot leave a visible section collapse.
  void setSections(std::vector<float> cuts, float gap);
  void setBuffered(float end);
  void setOnPreview(std::function<void(std::optional<double>)> callback);

  [[nodiscard]] double value() const noexcept { return m_value; }
  void setOnLevelChanged(std::function<void()> callback) { m_onLevelChanged = std::move(callback); }
  [[nodiscard]] float normalizedValue() const noexcept;
  [[nodiscard]] double minValue() const noexcept { return m_min; }
  [[nodiscard]] double maxValue() const noexcept { return m_max; }
  [[nodiscard]] bool enabled() const noexcept { return m_enabled; }
  [[nodiscard]] bool wheelAdjustEnabled() const noexcept { return m_wheelAdjustEnabled; }
  [[nodiscard]] bool dragging() const noexcept;
  [[nodiscard]] InputArea* inputArea() const noexcept { return m_inputArea; }
  // Where the knob's centre sits for a normalized value, in the slider's coordinates.
  [[nodiscard]] float xAt(float normalized) const noexcept;

private:
  void doLayout(Renderer& renderer) override;
  LayoutSize doMeasure(Renderer& renderer, const LayoutConstraints& constraints) override;
  void doArrange(Renderer& renderer, const LayoutRect& rect) override;
  // Where the value sits on the track, in the slider's coordinates: the knob's centre travels between its own two ends,
  // a filled level uses the full width.
  struct Travel {
    float start = 0.0F;
    float length = 0.0F;
  };
  [[nodiscard]] Travel travel() const noexcept;
  [[nodiscard]] float thumbInset(float trackWidth) const noexcept;
  [[nodiscard]] float valueX() const noexcept { return xAt(normalizedValue()); }
  [[nodiscard]] double valueAt(float x) const;
  // The value `count` key steps above `from`.
  [[nodiscard]] double stepped(double from, double count) const noexcept;
  // Where `value` lies from the minimum (0) to the maximum (1).
  [[nodiscard]] double positionOf(double value) const noexcept;
  void updateFromLocalX(float x);
  void preview(float x);
  void endPreview();
  void syncFocusRing();
  void updateSections();
  void updateGeometry();
  void applyVisualState();
  void onPaletteToneChanged() override { applyVisualState(); }
  [[nodiscard]] double snapped(double value) const noexcept;

  struct Sections;
  struct Track;
  Track* m_track = nullptr;
  RectNode* m_fill = nullptr;
  RectNode* m_thumb = nullptr;
  InputArea* m_inputArea = nullptr;

  std::function<void(double)> m_onValueChanged;
  std::function<void()> m_onLevelChanged;
  std::function<void()> m_onDragEnd;
  Signal<>::ScopedConnection m_paletteConn;

  double m_min = 0.0;
  double m_max = 100.0;
  double m_step = 1.0;
  double m_stepRatio = 0.0;
  double m_value = 50.0;
  bool m_enabled = true;
  bool m_wheelAdjustEnabled = false;
  bool m_filled = false;
  struct Colors {
    ColorRole fill;
    ColorRole track;
  };
  std::optional<Colors> m_colors;
  float m_trackRadius = 0.0F;
  float m_trackHeight = Style::scaledDefault(Style::sliderTrackHeight);
  float m_thumbSizePx = Style::scaledDefault(Style::sliderThumbSize);
  float m_thumbPressScale = 1.0F;
  float m_controlHeightPx = Style::scaledDefault(Style::controlHeight);
  float m_grabOffset = 0.0F; // pointer minus knob centre, while the knob is held
  FocusRing m_focusRing;
};
