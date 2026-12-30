#pragma once

#include <memory>
#include <span>

struct wlr_output_layout;

namespace andromeda {

  class Output;

  // What an output asks about its place among the others. Screens implements it.
  class ScreenListPort {
  public:
    ScreenListPort(const ScreenListPort&) = delete;
    ScreenListPort& operator=(const ScreenListPort&) = delete;

    // Null until the display exists.
    [[nodiscard]] virtual wlr_output_layout* layout() const = 0;
    [[nodiscard]] virtual std::span<const std::unique_ptr<Output>> all() const = 0;
    // The output whose layout box holds the layout point, or nullptr in a gap between outputs.
    [[nodiscard]] virtual Output* at(double lx, double ly) const = 0;

  protected:
    ScreenListPort() = default;
    ~ScreenListPort() = default;
  };

} // namespace andromeda
