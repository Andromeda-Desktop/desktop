#include "ui/popup_return.h"

#include "core/deferred_call.h"
#include "core/ui_phase.h"
#include "design_tokens.h"
#include "platform/display.h"
#include "render/animation/animation_manager.h"
#include "render/animation/motion_service.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/image_node.h"
#include "render/scene/node.h"
#include "ui/controls/box.h"
#include "ui/style.h"

#include <algorithm>
#include <memory>
#include <utility>
#include <vector>

namespace {

  // Opacity 1/256: the first step of a fade that nobody sees.
  constexpr float kInvisible = 1.0F / 256.0F;

  struct Returning {
    std::uint64_t id = 0;
    const Surface* parent = nullptr;
    RenderContext* context = nullptr;
    RenderTarget frame;
    AnimationManager animations;
    popup_chrome::CardGlass glass;
    // The picture holds the drawn card; the glass only needs one to switch its fill.
    std::unique_ptr<Box> card;
    Node root;
    std::unique_ptr<Popup> surface;
    Signal<>::ScopedConnection parentEnding;
    float scale = 1.0F;
    float opacity = 1.0F;

    ~Returning() {
      parentEnding.disconnect();
      surface.reset();
      (void)context->backend().makeCurrentNoSurface();
      frame.destroy();
    }

    void apply() {
      root.setScale(scale);
      root.setOpacity(opacity);
      glass.apply(scale, opacity);
      if (surface != nullptr) {
        surface->requestRedraw();
      }
    }
  };

  std::vector<std::unique_ptr<Returning>>& returning() {
    // Never destroyed: at exit the render context is gone before the statics are.
    static auto& list = *new std::vector<std::unique_ptr<Returning>>();
    return list;
  }

  Returning* find(std::uint64_t id) {
    const auto it = std::ranges::find(returning(), id, [](const auto& entry) { return entry->id; });
    return it != returning().end() ? it->get() : nullptr;
  }

  template <typename Pred> void endWhere(Pred pred) {
    std::vector<std::unique_ptr<Returning>> ended;
    std::erase_if(returning(), [&](std::unique_ptr<Returning>& entry) {
      if (!pred(*entry)) {
        return false;
      }
      ended.push_back(std::move(entry));
      return true;
    });
  }

  void end(std::uint64_t id) {
    endWhere([id](const Returning& entry) { return entry.id == id; });
  }

  // The last frame of `popup` at rest, as a texture in `frame`.
  TextureId drawPicture(RenderContext& context, Popup& popup, Node& scene, RenderTarget& frame) {
    scene.setScale(1.0F);
    scene.setOpacity(1.0F);
    return context.renderStill(frame, popup.renderTarget(), scene);
  }

} // namespace

namespace popup_return {

  void play(
      Display& display, RenderContext& context, Popup& popup, Node& scene, const Place& place, const Motion& motion,
      const std::optional<popup_chrome::CardShape>& glass
  ) {
    const auto& service = MotionService::instance();
    if (!service.enabled() || !popup.hasPresented() || !context.glReady() || motion.opacity <= kInvisible
        || currentUiPhase() != UiPhase::Idle || !display.isLive(place.parent.surface)) {
      return;
    }

    static std::uint64_t lastId = 0;
    auto entry = std::make_unique<Returning>();
    Returning& self = *entry;
    const std::uint64_t id = ++lastId;
    self.id = id;
    self.parent = place.parent.surface;
    self.context = &context;
    const TextureId picture = drawPicture(context, popup, scene, self.frame);
    self.root.setPaletteTone(scene.paletteTone());
    if (!picture) {
      return;
    }

    const auto width = static_cast<float>(popup.width());
    const auto height = static_cast<float>(popup.height());
    self.root.setAnimationManager(&self.animations);
    self.root.setSize(width, height);
    self.root.setTransformOrigin(motion.originX, motion.originY);
    auto image = std::make_unique<ImageNode>();
    image->setTextureId(picture);
    image->setPremultiplied(true);
    image->setUvRect({0.0F, 1.0F, 1.0F, -1.0F}); // the frame's rows start at the bottom
    image->setFrameSize(width, height);
    self.root.addChild(std::move(image));
    self.scale = motion.scale;
    self.opacity = motion.opacity;

    self.surface = display.createPopup();
    self.surface->setOwner();
    self.surface->setRenderContext(&context);
    self.surface->setAnimationManager(&self.animations);
    self.surface->setSceneRoot(&self.root);
    self.surface->setDismissedCallback([id] { DeferredCall::callLater([id] { end(id); }); });
    self.parentEnding = place.parent.surface->ending().connect([id] { end(id); });
    Popup* surface = self.surface.get();
    returning().push_back(std::move(entry));

    PopupSurfaceConfig config{
        .width = popup.width(),
        .height = popup.height(),
        .anchor = PopupAnchor::TopLeft,
        .gravity = PopupGravity::BottomRight,
        .offsetX = place.x,
        .offsetY = place.y,
        .grab = false,
        .inert = true,
    };
    if (glass) {
      const popup_motion::Rect& card = glass->rect;
      config.opening = OpeningGlass{
          .role = glass->role,
          .rect = {static_cast<int>(card.x), static_cast<int>(card.y), static_cast<int>(card.width), static_cast<int>(card.height)},
          .goesOnFrom = &popup,
      };
    }
    const bool shown = surface->initialize(place.parent, std::move(config));
    if (find(id) == nullptr) {
      return;
    }
    if (!shown) {
      end(id);
      return;
    }
    surface->setInputRegion({});
    if (glass.has_value()) {
      self.card = std::make_unique<Box>();
      self.glass.build(
          *surface, *glass, *self.card, self.root, motion.originX, motion.originY, motion.scale, motion.opacity
      );
    }
    self.apply();
    if (!service.reduced()) {
      self.animations.animateSpring(
          motion.scale, Tokens::motionReturnScale, Style::spring(Tokens::springClose),
          [&self](float v) {
            self.scale = v;
            self.apply();
          },
          {}, nullptr, motion.scaleVelocity, Unit::Scale
      );
    }
    self.animations.animateSpring(
        motion.opacity, 0.0F, Style::spring(Tokens::springFadeOut),
        [&self](float v) {
          self.opacity = std::max(v, 0.0F);
          self.apply();
        },
        // Out of the animation tick: the frame of this surface runs it.
        [id] { DeferredCall::callLater([id] { end(id); }); }, nullptr, motion.opacityVelocity
    );
    surface->renderNow();
    if (!surface->hasPresented()) {
      end(id);
    }
  }

  void endOver(const Surface* parent) {
    endWhere([parent](const Returning& entry) { return entry.parent == parent; });
  }

} // namespace popup_return
