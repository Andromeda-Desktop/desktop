#pragma once

#include <cstdint>

namespace andromeda {

  // What the parts below LargeTextReader ask of it.
  class LargeTextPart {
  public:
    LargeTextPart(const LargeTextPart&) = delete;
    LargeTextPart& operator=(const LargeTextPart&) = delete;

    virtual void answer(uint32_t serial, bool shown) = 0;
    // Super and Ctrl are held alone: hover click waits meanwhile.
    [[nodiscard]] virtual bool holding() const = 0;

  protected:
    LargeTextPart() = default;
    ~LargeTextPart() = default;
  };

} // namespace andromeda
