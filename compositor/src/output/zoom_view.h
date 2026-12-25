#pragma once

#include <cstdint>

namespace andromeda {

  enum class ZoomStyle : uint8_t { Full, Lens };
  // Where the view, or the lens, sits for a pointer.
  enum class ZoomPointer : uint8_t { Centred, Edge, Proportional };

  // input.accessibility.zoom*.
  struct ZoomSettings {
    static constexpr double kMinLevel = 1.25;
    static constexpr double kMaxLevel = 15.0;
    static constexpr double kStep = 1.25;

    bool enabled = false;
    double level = 2.0; // kept while off
    ZoomStyle style = ZoomStyle::Full;
    ZoomPointer pointer = ZoomPointer::Centred;
    bool followCaret = true;
    bool followFocus = true;

    [[nodiscard]] double factor() const { return enabled ? level : 1.0; }
    // One key step: +1 magnifies more, from off the lowest level; -1 less, and off below the lowest level.
    void step(int direction);
    bool operator==(const ZoomSettings&) const = default;
  };

  struct ZoomRect {
    double x = 0;
    double y = 0;
    double width = 0;
    double height = 0;
    bool operator==(const ZoomRect&) const = default;
  };

  // What a zoomed screen shows: `source`, part of its content, fills `dest`, part of the screen.
  struct ZoomPlacement {
    ZoomRect source;
    ZoomRect dest;
    // Turns a point of the screen into the point of the content shown there.
    void contentAt(double& x, double& y) const;
    bool operator==(const ZoomPlacement&) const = default;
  };

  // The magnifier's view of one screen, in its logical pixels. The newest cause wins: the pointer the user moved, or
  // the caret or focused control that was followed last.
  class ZoomView {
  public:
    struct Metrics {
      double margin = 0.125;   // of the view, kept around a followed rectangle
      double lens = 1.0 / 3.0; // of the screen, each side
    };

    void setMetrics(const Metrics& metrics) { m_metrics = metrics; }
    void setScreen(double width, double height);
    void setMode(ZoomStyle style, ZoomPointer pointer);
    // The factor asked for; place() may be asked for any factor on the way there.
    void setFactor(double factor);
    // The user moved the pointer. `absolute`: the device points at the screen, so what it points at stays put.
    void movePointer(double x, double y, bool absolute);
    // The compositor moved it: a followed rectangle keeps the view.
    void warpPointer(double x, double y);
    void follow(const ZoomRect& rect);

    [[nodiscard]] bool followsPointer() const { return !m_followsRect; }
    // A lens following something else shows the pointer away from where it clicks; it is hidden until it moves.
    [[nodiscard]] bool pointerDisplaced() const;
    [[nodiscard]] ZoomPlacement place(double factor) const;

  private:
    struct Axis {
      double screen = 1;
      double pointer = 0;
      double centre = 0; // of the view, or of the lens, at the factor asked for
      double start = 0;  // the followed rectangle
      double length = 0;
    };

    [[nodiscard]] double window(const Axis& axis, double size) const;
    [[nodiscard]] double windowSize(const Axis& axis) const;
    void placePointer(double x, double y);
    void pushToPointer();
    void bringRect();
    [[nodiscard]] ZoomPlacement lens(double factor) const;

    Metrics m_metrics;
    Axis m_x;
    Axis m_y;
    double m_factor = 1;
    ZoomStyle m_style = ZoomStyle::Full;
    ZoomPointer m_mode = ZoomPointer::Centred;
    bool m_followsRect = false;
    bool m_absolute = false;
    bool m_hasPointer = false;
  };

} // namespace andromeda
