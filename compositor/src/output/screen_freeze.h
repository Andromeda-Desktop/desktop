#pragma once

#include "output/screen_freeze_phase.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

struct wl_event_source;
struct wlr_box;
struct wlr_buffer;
struct wlr_scene_tree;

namespace andromeda {

  class HeldFrame;
  class Output;
  class OutputFrame;
  struct ModelContext;

  // The buffers a held still shows on one output.
  struct StillPicture {
    // What the client gets: secure surfaces black.
    wlr_buffer* shown = nullptr;
    // The frame as the screen had it. It shows through at the `secure` boxes (buffer pixels), marked so that captures
    // paint them black.
    wlr_buffer* live = nullptr;
    const std::vector<wlr_box>& secure;
    bool hdr = false;
  };

  // The one owner of an output's frame freeze (output/screen_freeze_phase.h): a theme switch holds a copy of the frame
  // and fades it out, a capture still holds it until it is released.
  class ScreenFreeze {
  public:
    ScreenFreeze(const ModelContext& model, Output& output, OutputFrame& frame);
    ~ScreenFreeze();
    ScreenFreeze(const ScreenFreeze&) = delete;
    ScreenFreeze& operator=(const ScreenFreeze&) = delete;

    [[nodiscard]] FreezePhase phase() const noexcept { return m_phase; }
    // The output leaves: a shell that waits for its theme capture is answered.
    void abandon();

    // dsk_shell_v1 freeze_frame / thaw_frame.
    void themeFreeze(uint32_t serial);
    void themeThaw(uint32_t serial);
    // A committed output buffer: a theme capture copies it.
    void frameCommitted(wlr_buffer* frame);
    void stepTheme(double nowMsec);

    // Starts a still's capture; false while a theme switch holds the output.
    [[nodiscard]] bool askStill();
    // Shows the still's frame above the desktop. False when it cannot be drawn; the capture then goes on.
    [[nodiscard]] bool holdStill(const StillPicture& picture);
    void releaseStill();
    // The tree over the held picture for the client's overlay; null without a still.
    [[nodiscard]] wlr_scene_tree* overlayTree() const noexcept { return m_overlayTree; }
    void showOverlay();

  private:
    bool advance(FreezeEvent event);
    void dropStillTree();
    static int onTimer(void* data);

    const ModelContext& m_model;
    Output& m_output;
    OutputFrame& m_frame;
    FreezePhase m_phase = FreezePhase::Idle;
    wl_event_source* m_timer = nullptr;
    // Exists in ThemeHeld, ThemeFading and ThemeRecapturing.
    std::unique_ptr<HeldFrame> m_themeFrame;
    uint32_t m_themeSerial = 0;
    // The frame clock at the fade's last step, ms; empty before its first.
    std::optional<double> m_themeStepMs;
    // Exists in the still phases: clipped to the output, with the held picture under the overlay tree.
    wlr_scene_tree* m_stillTree = nullptr;
    wlr_scene_tree* m_pictureTree = nullptr;
    wlr_scene_tree* m_overlayTree = nullptr;
  };

} // namespace andromeda
