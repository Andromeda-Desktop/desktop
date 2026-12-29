#pragma once

#include <cstdint>

struct wlr_input_device;

namespace andromeda {

  // What the parts below EisInput ask of it.
  class EisPart {
  public:
    EisPart(const EisPart&) = delete;
    EisPart& operator=(const EisPart&) = delete;

    [[nodiscard]] virtual bool ownsDevice(const wlr_input_device* device) const = 0;
    virtual void applyConfig() = 0;

  protected:
    EisPart() = default;
    ~EisPart() = default;
  };

} // namespace andromeda
