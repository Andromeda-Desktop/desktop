#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

extern "C" {
#include <wlr/util/box.h>
}

struct wl_client;
struct wl_resource;
struct wlr_buffer;
struct wlr_render_texture_options;

namespace andromeda {

  class Output;
  class Server;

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

  // dsk_still_v1: one still at a time holds every screen (output/screen_freeze.h) until its object is destroyed.
  class StillCapture {
  public:
    explicit StillCapture(Server& server);
    ~StillCapture();
    StillCapture(const StillCapture&) = delete;
    StillCapture& operator=(const StillCapture&) = delete;

    // With `sharedMemory` every buffer is a sealed memfd, for a client that cannot import dmabufs.
    void create(wl_client* client, uint32_t id, bool pointer, bool sharedMemory);
    // For the frame `output` builds now; null when it is not part of a capture.
    [[nodiscard]] std::unique_ptr<StillTake> prepare(Output& output);
    // The frame of `take` was committed.
    void taken(Output& output, std::unique_ptr<StillTake> take);
    void captureFailed(const Output& output);
    // An output's theme fade ended: a still that waits for it may start.
    void screenIdle();
    // The session locks or goes to sleep.
    void sessionLocked();
    void sessionSleeping();
    void outputRemoved(const Output& output);
    // A mode, scale, transform, position or desktop membership may have changed.
    void outputsChanged();

  private:
    struct Still;
    struct ShmCopy;

    static void onCopied(void* data, bool ok);
    static void handleResourceDestroyed(wl_resource* resource);
    static void handleDestroy(wl_client* client, wl_resource* resource);
    static void handleAddOverlay(wl_client* client, wl_resource* resource, wl_resource* surface);
    static int onOverlayTimer(void* data);

    void addOverlay(wl_resource* resource, wl_client* client, wl_resource* surface);
    void start();
    void liftOverlays();
    void armOverlayTimer();
    // Reads every buffer back into shared memory, then delivers.
    void readBack();
    void deliver();
    void fail(uint32_t reason);
    // `options.texture` drawn into a new buffer of `options.dst_box`'s size; null on failure.
    [[nodiscard]] LockedBuffer draw(Output& output, uint32_t format, const wlr_render_texture_options& options);
    void release(Still& still);
    [[nodiscard]] bool collectWindows(Output& output, StillTake& take);
    [[nodiscard]] bool takePointer(Output& output, StillTake& take);

    Server& m_server;
    std::unique_ptr<Still> m_still;
    // Every dsk_still_v1, the ended ones too.
    std::vector<wl_resource*> m_resources;
  };

} // namespace andromeda
