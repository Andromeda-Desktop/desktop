#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

extern "C" {
#include <wlr/util/box.h>
}

struct wlr_buffer;

namespace andromeda {

  class Output;

  struct WlrBufferUnlock {
    void operator()(wlr_buffer* buffer) const;
  };
  using LockedBuffer = std::unique_ptr<wlr_buffer, WlrBufferUnlock>;

  struct StillWindow {
    std::string identifier;
    std::string title;
    std::string appId;
    wlr_box box{};
    uint32_t cornerRadius = 0;
    uint32_t stacking = 0;
    LockedBuffer picture;
  };

  struct StillPointer {
    int x = 0;
    int y = 0;
    int hotspotX = 0;
    int hotspotY = 0;
    LockedBuffer picture;
  };

  // What one output's captured frame shows, gathered as that frame is built.
  struct StillTake {
    // The still it is drawn for.
    uint64_t still = 0;
    bool hdr = false;
    // The frame as the output encodes it, without the pointer.
    LockedBuffer frame;
    // Secure surfaces, in buffer pixels.
    std::vector<wlr_box> secure;
    // The windows that no other screen shows sharper.
    std::vector<StillWindow> windows;
    std::optional<StillPointer> pointer;
    uint32_t primaries = 0;
    uint32_t transferFunction = 0;
    uint32_t sdrWhite = 0;
    uint32_t sdrTransfer = 0;
    // Set by the scene once `frame` is written.
    bool written = false;
  };

  // What an output gives to and tells a still of the screens. StillCapture implements it; the calls are direct.
  class StillPort {
  public:
    StillPort(const StillPort&) = delete;
    StillPort& operator=(const StillPort&) = delete;

    // For the frame `output` builds now; null when it is not part of a capture.
    [[nodiscard]] virtual std::unique_ptr<StillTake> prepare(Output& output) = 0;
    // The frame of `take` was committed.
    virtual void taken(Output& output, std::unique_ptr<StillTake> take) = 0;
    virtual void captureFailed(const Output& output) = 0;
    // An output's theme fade ended: a still that waits for it may start.
    virtual void screenIdle() = 0;
    // A mode, scale, transform, position or desktop membership may have changed.
    virtual void outputsChanged() = 0;

  protected:
    StillPort() = default;
    ~StillPort() = default;
  };

  // Stands in before still capture exists and after it: no frame is part of a still.
  [[nodiscard]] StillPort& noStill();

} // namespace andromeda
