#include "output/screen_freeze.h"

#include "core/log.h"
#include "core/render_device.h"
#include "model/model_context.h"
#include "model/overlay_port.h"
#include "model/still_port.h"
#include "output/held_frame.h"
#include "output/output_frame.h"
#include "scene/scene_layers.h"
#include "settings/appearance_settings.h"
#include "surface/client_protocols.h"
#include "surface/color_description.h"
#include "surface/dsk_surface.h"
#include "wlr.h"

#include <cmath>
#include <utility>

namespace andromeda {
  namespace {
    constexpr Logger kLog("screen-freeze");

    // A picture of the screen in `tree`: `box` is in the output's transformed pixels, drawn 1:1 at every scale.
    wlr_scene_buffer* placePicture(
        wlr_scene_tree* tree, wlr_buffer* buffer, const wlr_output* output, int originX, int originY, const wlr_box& box
    ) {
      wlr_scene_buffer* node = wlr_scene_buffer_create(tree, buffer);
      if (node == nullptr) {
        return nullptr;
      }
      // Pointer hit tests pass through it to the surfaces below.
      node->point_accepts_input = [](wlr_scene_buffer*, double*, double*) { return false; };
      const double scale = output->scale;
      const double x = box.x / scale;
      const double y = box.y / scale;
      const double width = box.width / scale;
      const double height = box.height / scale;
      const int left = static_cast<int>(std::floor(x));
      const int top = static_cast<int>(std::floor(y));
      wlr_scene_node_set_position(&node->node, originX + left, originY + top);
      wlr_scene_buffer_set_dest_size(
          node, static_cast<int>(std::ceil(x + width)) - left, static_cast<int>(std::ceil(y + height)) - top
      );
      wlr_scene_buffer_set_transform(node, output->transform);
      // An exact box also keeps the node from occluding: the clients below keep their frame callbacks.
      const wlr_fbox exact{.x = x - left, .y = y - top, .width = width, .height = height};
      wlr_scene_buffer_set_exact_box(node, &exact);
      return node;
    }

    // The scene decodes a PQ frame as PQ instead of encoding its values a second time.
    void describeHdr(wlr_scene_buffer* node) {
      const ColorLuminances defaults = defaultColorLuminances(WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST2084_PQ);
      const wlr_color_luminances luminances{.min = defaults.min, .max = defaults.max, .reference = defaults.reference};
      wlr_scene_buffer_set_transfer_function(node, WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ);
      wlr_scene_buffer_set_primaries(node, WLR_COLOR_NAMED_PRIMARIES_BT2020);
      wlr_scene_buffer_set_luminances(node, &luminances, true);
    }
  } // namespace

  ScreenFreeze::ScreenFreeze(const ModelContext& model, Output& output, OutputFrame& frame)
      : m_model(model), m_output(output), m_frame(frame) {}

  ScreenFreeze::~ScreenFreeze() {
    if (m_timer != nullptr) {
      wl_event_source_remove(m_timer);
    }
    dropStillTree();
  }

  void ScreenFreeze::abandon() {
    const bool unanswered = themeFreezeUnanswered(std::exchange(m_phase, FreezePhase::Idle));
    if (unanswered) {
      m_model.ports.overlay->outputFrozen();
    }
  }

  bool ScreenFreeze::advance(FreezeEvent event) {
    using enum FreezePhase;
    const std::optional<FreezePhase> next = freezeNext(m_phase, event);
    if (!next) {
      return false;
    }
    const FreezePhase from = std::exchange(m_phase, *next);
    m_frame.applyDirectScanoutConfig();
    if (*next == Idle) {
      m_themeFrame.reset();
    }
    if (m_timer == nullptr) {
      m_timer = wl_event_loop_add_timer(wl_display_get_event_loop(m_model.device.display()), onTimer, this);
    }
    wl_event_source_timer_update(m_timer, freezeTimerMs(*next));
    if (*next == ThemeFading) {
      m_themeFrame->release(appearanceSettings().reduceMotion);
      m_themeStepMs.reset();
    }
    if (*next != Idle) {
      wlr_output_schedule_frame(m_frame.wlr());
    }
    if (themeFreezeUnanswered(from) && !themeFreezeUnanswered(*next)) {
      m_model.ports.overlay->outputFrozen();
    }
    if (*next == Idle) {
      m_model.ports.still->screenIdle();
    }
    return true;
  }

  void ScreenFreeze::themeFreeze(uint32_t serial) {
    m_themeSerial = serial;
    // A held frame is still what the screen shows, so a newer switch keeps it. A fading one is only part of the
    // picture, so the screen is copied again.
    (void)advance(FreezeEvent::ThemeFreeze);
  }

  void ScreenFreeze::themeThaw(uint32_t serial) {
    if (serial == m_themeSerial) {
      (void)advance(FreezeEvent::ThemeThaw);
    }
  }

  void ScreenFreeze::frameCommitted(wlr_buffer* frame) {
    if (!themeCapturingPhase(m_phase)) {
      return;
    }
    std::unique_ptr<HeldFrame> copy =
        HeldFrame::copy(m_frame.wlr(), m_model.device.renderer(), frame, m_model.layers.heldFrame());
    if (copy == nullptr) {
      kLog.warn("output '{}': theme frame copy failed; switching without a new fade", m_frame.wlr()->name);
      (void)advance(FreezeEvent::TimedOut);
      return;
    }
    m_themeFrame = std::move(copy);
    int width = 0;
    int height = 0;
    wlr_output_effective_resolution(m_frame.wlr(), &width, &height);
    m_themeFrame->setBox(m_frame.sceneOutput()->x, m_frame.sceneOutput()->y, width, height);
    wlr_scene_node_raise_to_top(&m_model.layers.heldFrame()->node);
    m_model.layers.raiseScreenCorners();
    (void)advance(FreezeEvent::FrameTaken);
  }

  void ScreenFreeze::stepTheme(double nowMsec) {
    if (m_phase != FreezePhase::ThemeFading) {
      return;
    }
    if (m_themeFrame->step(crossStep(m_themeStepMs, nowMsec))) {
      wlr_output_schedule_frame(m_frame.wlr());
    } else {
      (void)advance(FreezeEvent::FadeSettled);
    }
  }

  bool ScreenFreeze::askStill() {
    if (!advance(FreezeEvent::StillAsked)) {
      return false;
    }
    m_stillTree = wlr_scene_tree_create(m_model.layers.still());
    const wlr_box box = m_frame.layoutBox();
    wlr_scene_tree_set_clip(m_stillTree, &box);
    m_pictureTree = wlr_scene_tree_create(m_stillTree);
    m_overlayTree = wlr_scene_tree_create(m_stillTree);
    // Layer surfaces are placed from their output's origin.
    wlr_scene_node_set_position(&m_overlayTree->node, box.x, box.y);
    // Off until the capture is done: an overlay mapped early is not part of the picture.
    wlr_scene_node_set_enabled(&m_overlayTree->node, false);
    return true;
  }

  bool ScreenFreeze::holdStill(const StillPicture& picture) {
    if (!stillCapturingPhase(m_phase)) {
      return false;
    }
    wlr_output* output = m_frame.wlr();
    const int originX = m_frame.sceneOutput()->x;
    const int originY = m_frame.sceneOutput()->y;
    wlr_box whole{};
    wlr_output_transformed_resolution(output, &whole.width, &whole.height);
    wlr_scene_buffer* base = placePicture(m_pictureTree, picture.shown, output, originX, originY, whole);
    if (base == nullptr) {
      return false;
    }
    if (picture.hdr) {
      describeHdr(base);
    }
    DskSurfaceManager* dsk = m_model.protocols.dskSurfaces.get();
    const wlr_box bounds{.x = 0, .y = 0, .width = picture.live->width, .height = picture.live->height};
    for (const wlr_box& secure : picture.secure) {
      wlr_box pixels{};
      if (!wlr_box_intersection(&pixels, &secure, &bounds)) {
        continue;
      }
      wlr_box shown{};
      wlr_box_transform(&shown, &pixels, output->transform, picture.live->width, picture.live->height);
      wlr_scene_buffer* crop = placePicture(m_pictureTree, picture.live, output, originX, originY, shown);
      if (crop == nullptr) {
        continue;
      }
      const wlr_fbox source{
          .x = static_cast<double>(pixels.x),
          .y = static_cast<double>(pixels.y),
          .width = static_cast<double>(pixels.width),
          .height = static_cast<double>(pixels.height),
      };
      wlr_scene_buffer_set_source_box(crop, &source);
      if (picture.hdr) {
        describeHdr(crop);
      }
      dsk->markSecureCopy(crop);
    }
    return advance(FreezeEvent::FrameTaken);
  }

  void ScreenFreeze::releaseStill() {
    // Before the phase moves: a theme capture that follows must not copy the held picture.
    dropStillTree();
    (void)advance(FreezeEvent::StillReleased);
  }

  void ScreenFreeze::showOverlay() {
    if (m_overlayTree != nullptr) {
      wlr_scene_node_set_enabled(&m_overlayTree->node, true);
    }
  }

  void ScreenFreeze::dropStillTree() {
    if (m_stillTree != nullptr) {
      wlr_scene_node_destroy(&std::exchange(m_stillTree, nullptr)->node);
      m_pictureTree = nullptr;
      m_overlayTree = nullptr;
    }
  }

  int ScreenFreeze::onTimer(void* data) {
    auto* self = static_cast<ScreenFreeze*>(data);
    if (stillCapturingPhase(self->m_phase)) {
      self->m_model.ports.still->captureFailed(self->m_output);
      return 0;
    }
    if (themeCapturingPhase(self->m_phase)) {
      kLog.warn(
          "output '{}': no frame within 200 ms of a theme freeze; switching without a new fade",
          self->m_frame.wlr()->name
      );
    }
    (void)self->advance(FreezeEvent::TimedOut);
    return 0;
  }

} // namespace andromeda
