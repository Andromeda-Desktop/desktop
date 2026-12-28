#pragma once

#include "model/still_port.h"

#include <cstdint>
#include <memory>
#include <vector>

struct wl_client;
struct wl_resource;
struct wlr_render_texture_options;

namespace andromeda {

  struct PolicyContext;

  // dsk_still_v1: one still at a time holds every screen (output/screen_freeze.h) until its object is destroyed.
  class StillCapture final : public StillPort {
  public:
    explicit StillCapture(const PolicyContext& context);
    ~StillCapture();
    StillCapture(const StillCapture&) = delete;
    StillCapture& operator=(const StillCapture&) = delete;

    // With `sharedMemory` every buffer is a sealed memfd, for a client that cannot import dmabufs.
    void create(wl_client* client, uint32_t id, bool pointer, bool sharedMemory);
    [[nodiscard]] std::unique_ptr<StillTake> prepare(Output& output) override;
    void taken(Output& output, std::unique_ptr<StillTake> take) override;
    void captureFailed(const Output& output) override;
    void screenIdle() override;
    void outputsChanged() override;
    // The session locks or goes to sleep.
    void sessionLocked();
    void sessionSleeping();
    void outputRemoved(const Output& output);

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

    const PolicyContext& m_context;
    std::unique_ptr<Still> m_still;
    // Every dsk_still_v1, the ended ones too.
    std::vector<wl_resource*> m_resources;
  };

} // namespace andromeda
