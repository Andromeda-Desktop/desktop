#include "shell/dock/dock_instance.h"
#include "core/input/pointer_axis.h"
#include "core/input/cursor_shape.h"

#include "compositors/compositor_platform.h"
#include "config/config_service.h"
#include "config/shadow_settings.h"
#include "core/ui_phase.h"
#include "render/animation/motion_service.h"
#include "render/core/render_styles.h"
#include "render/render_context.h"
#include "render/scene/input_area.h"
#include "render/scene/node.h"
#include "shell/chrome_windows.h"
#include "dock/dock_geometry.h"
#include "shell/dock/dock_items.h"
#include "ui/surface_shadow.h"
#include "shell/tooltip/tooltip_manager.h"
#include "ui/builders.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "wayland/dsk_surface_client.h"
#include "wayland/glass_surface.h"
#include "wayland/layer_surface.h"
#include "wayland/surface.h"

#include <algorithm>
#include <cmath>
#include <wayland-client-protocol.h>

namespace shell::dock {

  namespace {

    constexpr float kDockBackgroundOpacity = 0.70F;

    void applyDockScrollOffset(DockInstance& instance, const DockSettings& cfg) {
      if (instance.row == nullptr) {
        return;
      }
      instance.scrollOffset = std::clamp(instance.scrollOffset, 0.0F, instance.maxScrollOffset);
      // The viewport grows past the pill start with magnification; the row stays put on screen.
      const float main = instance.zoomGrow[0] - instance.scrollOffset;
      if (shell::dock::isVerticalEdge(cfg.position)) {
        instance.row->setPosition(instance.row->x(), main);
      } else {
        instance.row->setPosition(main, instance.row->y());
      }
    }

  } // namespace

  bool prepareFrame(
      DockInstance& instance, DockInstanceDependencies deps, const DockInstanceCallbacks& callbacks, bool needsUpdate,
      bool needsLayout
  ) {
    if (instance.surface == nullptr) {
      return false;
    }

    const auto width = instance.surface->width();
    const auto height = instance.surface->height();
    if (width == 0 || height == 0) {
      return false;
    }

    deps.renderContext.makeCurrent(instance.surface->renderTarget());

    bool needsModelRebuild = false;
    if (needsUpdate || instance.sceneRoot == nullptr) {
      UiPhaseScope updatePhase(UiPhase::Update);
      if (callbacks.syncModel) {
        needsModelRebuild = callbacks.syncModel(instance);
      }
    }

    const bool needsSceneBuild = instance.sceneRoot == nullptr
        || static_cast<std::uint32_t>(std::round(instance.sceneRoot->width())) != width
        || static_cast<std::uint32_t>(std::round(instance.sceneRoot->height())) != height;
    if (needsSceneBuild || needsLayout || needsModelRebuild) {
      UiPhaseScope layoutPhase(UiPhase::Layout);
      if (needsModelRebuild && instance.sceneRoot != nullptr && callbacks.rebuildItems) {
        callbacks.rebuildItems(instance);
        if (instance.awaitingResizeConfigure) {
          return false;
        }
      }
      buildScene(instance, deps, callbacks);
      return true;
    }
    if (needsUpdate && callbacks.updateVisuals) {
      callbacks.updateVisuals(instance);
    }
    return false;
  }

  namespace {
    MotionService::Reveal dockPose(const DockInstance& instance) {
      if (instance.compositorSlide) {
        return MotionService::Reveal{};
      }
      return instance.shown && instance.hideOpacity >= 0.999F ? MotionService::Reveal{}
                                                              : MotionService::instance().reveal(instance.hideOpacity);
    }
  } // namespace

  void syncDockSlideLayerTransform(DockInstance& instance, const DockSettings& /*cfg*/) {
    if (instance.slideRoot == nullptr) {
      return;
    }
    const MotionService::Reveal pose = dockPose(instance);
    instance.slideRoot->setPosition(instance.slideHiddenDx * pose.away, instance.slideHiddenDy * pose.away);
    instance.slideRoot->setOpacity(pose.opacity * instance.arrivalOpacity);
  }

  // Never hit-test the slide-translated panel — it goes off-surface when hiding reverses before hideOpacity recovers.
  void
  syncDockAutoHideInputRegion(DockInstance& instance, const DockSettings& cfg, DockPanelGeometry panelGeometry) {
    if (instance.surface == nullptr) {
      return;
    }
    // A pill grown by magnification keeps the pointer inside its grown ends.
    if (shell::dock::isVerticalEdge(cfg.position)) {
      panelGeometry.panelY -= instance.zoomGrow[0];
      panelGeometry.panelH += instance.zoomGrow[0] + instance.zoomGrow[1];
    } else {
      panelGeometry.panelX -= instance.zoomGrow[0];
      panelGeometry.panelW += instance.zoomGrow[0] + instance.zoomGrow[1];
    }
    const int surfW = static_cast<int>(instance.surface->width());
    const int surfH = static_cast<int>(instance.surface->height());
    if (surfW <= 0 || surfH <= 0) {
      return;
    }

    if (instance.visibility.aside()) {
      instance.surface->setInputRegion({});
      return;
    }

    if (shell::chromeReservesEdge(cfg.hide)) {
      instance.surface->setInputRegion(
          shell::dock::computeInputRegion(cfg, panelGeometry, surfW, surfH, false, instance.fractionalScale)
      );
      return;
    }

    const bool fullSurface = instance.pointerInside || (cfg.hide == shell::ChromeHiding::WhenCovered && instance.shown);
    if (fullSurface) {
      if (shell::dock::isVerticalEdge(cfg.position)) {
        const int y = std::clamp(static_cast<int>(std::floor(panelGeometry.panelY)), 0, surfH);
        const int h = std::clamp(static_cast<int>(std::ceil(panelGeometry.panelH)), 0, surfH - y);
        instance.surface->setInputRegion({InputRect{0, y, surfW, h}});
      } else {
        const int x = std::clamp(static_cast<int>(std::floor(panelGeometry.panelX)), 0, surfW);
        const int w = std::clamp(static_cast<int>(std::ceil(panelGeometry.panelW)), 0, surfW - x);
        instance.surface->setInputRegion({InputRect{x, 0, w, surfH}});
      }
      return;
    }
    instance.surface->setInputRegion(
        shell::dock::computeInputRegion(cfg, DockPanelGeometry{}, surfW, surfH, true, instance.fractionalScale)
    );
  }

  // The hide spring calls this every frame; send only a changed clip. An empty clip hides the shape.
  void setDockShapeClip(DockInstance& instance, const DockSettings& cfg, const DskSurfaceClient::Value& clip) {
    if (instance.shapeClip == clip) {
      return;
    }
    instance.shapeClip = clip;
    instance.shape->set(DskSurfaceClient::Property::Clip, clip);
    const double radius = dockCornerRadius(cfg);
    instance.shape->set(DskSurfaceClient::Property::Radius, {std::min({radius, clip[2] * 0.5, clip[3] * 0.5}), 0.0, 0.0, 0.0});
  }

  void applyDockZoomGrow(DockInstance& instance, const DockSettings& cfg, float start, float end) {
    if (instance.panel == nullptr || instance.viewport == nullptr
        || (start == instance.zoomGrow[0] && end == instance.zoomGrow[1])) {
      return;
    }
    const float shiftStart = start - instance.zoomGrow[0];
    instance.zoomGrow = {start, end};
    const bool vert = shell::dock::isVerticalEdge(cfg.position);
    DockPanelGeometry grown = instance.restPanel;
    if (vert) {
      grown.panelY -= start;
      grown.panelH += start + end;
    } else {
      grown.panelX -= start;
      grown.panelW += start + end;
    }
    // The hover tick owns these sizes: setFrameSize, since a layout of slideRoot would put the row items back at rest.
    instance.panel->setPosition(grown.panelX, grown.panelY);
    instance.panel->setFrameSize(grown.panelW, grown.panelH);
    if (instance.shadow != nullptr) {
      instance.shadow->setPosition(
          instance.shadow->x() - (vert ? 0.0F : shiftStart), instance.shadow->y() - (vert ? shiftStart : 0.0F)
      );
      instance.shadow->setFrameSize(grown.panelW, grown.panelH);
    }
    if (vert) {
      instance.viewport->setPosition(instance.viewport->x(), grown.panelY);
      instance.viewport->setFrameSize(instance.viewport->width(), grown.panelH);
    } else {
      instance.viewport->setPosition(grown.panelX, instance.viewport->y());
      instance.viewport->setFrameSize(grown.panelW, instance.viewport->height());
    }
    applyDockScrollOffset(instance, cfg);
    syncDockAutoHideInputRegion(instance, cfg, instance.restPanel);
    applyDockCompositorBlur(instance, cfg);
  }

  namespace {
    bool dockGlassVisible(const DockInstance& instance, const DockSettings& cfg) {
      return cfg.compositorBlur && (instance.hideOpacity >= 0.02F || instance.compositorSliding);
    }
  }

  void applyDockCompositorBlur(DockInstance& instance, const DockSettings& cfg) {
    if (instance.surface == nullptr) {
      return;
    }
    // Compositor blur is independent of scene opacity — clear it while auto-hide
    // has faded the dock out so a transparent buffer does not leave a blur halo.
    const bool visible = dockGlassVisible(instance, cfg);
    if (!visible) {
      if (instance.shape != nullptr) {
        setDockShapeClip(instance, cfg, {});
      } else {
        instance.surface->clearGlassCard();
      }
      return;
    }
    if (instance.panel == nullptr) {
      return;
    }
    float absX = 0.0F;
    float absY = 0.0F;
    Node::absolutePosition(instance.panel, absX, absY);

    const double x = absX;
    const double y = absY;
    const double w = instance.panel->width();
    const double h = instance.panel->height();
    const float opacity = dockPose(instance).opacity;
    if (instance.shape != nullptr) {
      // Unrounded: the compositor draws the shape's edge and rim at the sub-pixel place of the panel's own border.
      setDockShapeClip(instance, cfg, {x, y, w, h});
      if (instance.shapeOpacity != opacity) {
        instance.shapeOpacity = opacity;
        instance.shape->set(DskSurfaceClient::Property::Opacity, {opacity, 0.0, 0.0, 0.0});
      }
      return;
    }
    // Without dsk shapes: the card owner sends the region.
    instance.surface->setGlassCard(GlassCard{
        .rect = {static_cast<float>(x), static_cast<float>(y), static_cast<float>(w), static_cast<float>(h)},
        .radius = std::clamp(dockCornerRadius(cfg), 0.0F, std::max(0.0F, static_cast<float>(std::min(w, h)) * 0.5F)),
        .opacity = opacity,
    });
  }


  void buildScene(DockInstance& instance, DockInstanceDependencies deps, const DockInstanceCallbacks& callbacks) {
    uiAssertNotRendering("shell::dock::buildScene");
    if (instance.surface == nullptr) {
      return;
    }
    if (instance.dsk == nullptr) {
      instance.dsk = instance.surface->dsk();
    }
    if (instance.dsk != nullptr && instance.dsk->hasShapes() && instance.shape == nullptr) {
      instance.shape = std::make_unique<DskShapeClient>(*instance.dsk);
      instance.shape->setOnInk([inst = &instance](glass::Ink ink, bool animate) {
        inst->glassInk.take(ink);
        if (inst->sceneRoot != nullptr) {
          inst->glassInk.show(*inst->sceneRoot, glass::Role::Dock, animate);
          inst->surface->requestRedraw();
        }
      });
    }

    Renderer& renderer = instance.surface->renderTarget().renderer();

    const auto& cfg = instance.config;
    const bool vert = shell::dock::isVerticalEdge(cfg.position);

    const auto w = static_cast<float>(instance.surface->width());
    const auto h = static_cast<float>(instance.surface->height());

    const auto& shadowConfig = shadowSettings(deps.config.config());
    auto currentContentLength = [&]() {
      return static_cast<float>(shell::dock::dockContentSize(
          cfg, instance.items.size() + shell::dock::dockLauncherButtonCount(cfg) + instance.trashCells(),
          instance.separatorCount(), shell::dock::dockGlyphCells(cfg, instance.trashCells())
      ));
    };
    const float cornerRadius = shell::dock::dockCornerRadius(cfg);
    const Radii radii{cornerRadius, cornerRadius, cornerRadius, cornerRadius};
    if (instance.shape != nullptr) {
      // Level 1 = the float plane (tokens elevation.e2), as the bar islands.
      const bool shadow = ui::surface_shadow::enabled(true, shadowConfig);
      instance.shape->set(DskSurfaceClient::Property::Elevation, {shadow ? 1.0 : 0.0, 0.0, 0.0, 0.0});
    }

    if (instance.sceneRoot == nullptr) {
      instance.sceneRoot = ui::node({});
      instance.sceneRoot->setAnimationManager(&instance.animations);
      instance.sceneRoot->setSize(w, h);
      instance.sceneRoot->setOpacity(1.0F);

      auto slide = ui::node({});
      slide->setParticipatesInLayout(false);
      instance.slideRoot = instance.sceneRoot->addChild(std::move(slide));

      // Shadow
      // A dock shape gets its shadow from the compositor (elevation).
      if (instance.shape == nullptr && ui::surface_shadow::enabled(true, shadowConfig)) {
        instance.shadow = static_cast<Box*>(instance.slideRoot->addChild(ui::box()));
      }

      // Panel background (icons render as a sibling so magnification can extend past the capsule).
      instance.panel = static_cast<Box*>(instance.slideRoot->addChild(
          ui::box({
              .configure = [radii](Box& box) {
                box.setRadii(radii);
                box.setClipChildren(false);
              },
          })
      ));
      instance.panel->setZIndex(0);

      // Clip overflow along the dock while retaining the cross-axis surface room used by magnification.
      auto viewport = ui::inputArea({});
      viewport->setClipChildren(true);
      viewport->setOnAxisHandler([inst = &instance](const InputArea::PointerData& data) {
        if (inst->row == nullptr || inst->maxScrollOffset <= 0.0F) {
          return false;
        }
        const auto& dockConfig = inst->config;
        const bool vertical = shell::dock::isVerticalEdge(dockConfig.position);
        const bool mainAxis =
            data.axis == (vertical ? PointerAxis::Vertical : PointerAxis::Horizontal);
        const bool verticalWheelOnHorizontalDock = !vertical && data.axis == PointerAxis::Vertical;
        if (!mainAxis && !verticalWheelOnHorizontalDock) {
          return false;
        }

        const float beforeOffset = inst->scrollOffset;
        inst->scrollOffset += data.scrollDelta(Style::scrollWheelStep);
        applyDockScrollOffset(*inst, dockConfig);
        shell::dock::applyDockOverflowEnds(*inst, dockConfig);
        if (std::abs(inst->scrollOffset - beforeOffset) >= 0.001F && inst->row != nullptr) {
          TooltipManager::instance().onContentMoved(inst->row, !inst->inputDispatcher.pointerCaptured());
        }
        inst->inputDispatcher.syncPointerHover();

        float viewportX = 0.0F;
        float viewportY = 0.0F;
        Node::absolutePosition(inst->viewport, viewportX, viewportY);
        (void)shell::dock::syncHoverPointerFromScene(
            *inst, dockConfig, viewportX + data.localX, viewportY + data.localY
        );
        if (inst->surface != nullptr) {
          inst->surface->requestFrameTick();
          inst->surface->requestRedraw();
        }
        return true;
      });
      instance.viewport = static_cast<InputArea*>(instance.slideRoot->addChild(std::move(viewport)));
      instance.row = static_cast<Flex*>(instance.viewport->addChild(makeDockItemRow(cfg, vert)));
      instance.row->setZIndex(1);

      // Wire up InputDispatcher.
      instance.inputDispatcher.setSceneRoot(instance.sceneRoot.get());
      instance.inputDispatcher.setCursorShapeCallback([&platform =
                                                           deps.platform](std::uint32_t serial, CursorShape shape) {
        platform.setCursorShape(serial, std::to_underlying(shape));
      });
      instance.inputDispatcher.setHoverChangeCallback(
          [inst = &instance, &platform = deps.platform,
           itemHover = callbacks.itemHover](InputArea* /*old*/, InputArea* next) {
            TooltipManager::instance().onHoverChange(next, inst->surface.get(), platform.wayland().outputId(inst->output));
            if (itemHover) {
              itemHover(*inst, next);
            }
          }
      );

      // Populate items and wire up palette reactivity.
      if (callbacks.rebuildItems) {
        callbacks.rebuildItems(instance);
      }

      instance.restPanel = shell::dock::computePanelGeometry(
          cfg, shadowConfig, w, h, instance.barDepth, currentContentLength()
      );
      if (!shell::chromeReservesEdge(cfg.hide)) {
        instance.shown = dockShouldShow(instance, deps.platform, shadowConfig, false);
        instance.arrivalOpacity = 1.0F;
        const bool startHidden = instance.visibility.aside() || !instance.shown;
        instance.hideOpacity = startHidden ? 0.0F : 1.0F;
      } else if (instance.transitionArrival) {
        instance.arrivalOpacity = 1.0F;
        instance.hideOpacity = instance.visibility.aside() ? 0.0F : 1.0F;
      } else {
        instance.arrivalOpacity = 0.0F;
        instance.hideOpacity = instance.visibility.aside() ? 0.0F : 1.0F;
        instance.animations.animateSpatial(
            0.0F, 1.0F, Style::spring(Tokens::springFade),
            [&instance](float v) {
              instance.arrivalOpacity = v;
              syncDockSlideLayerTransform(instance, instance.config);
            },
            {}, instance.slideRoot
        );
      }

      instance.surface->setSceneRoot(instance.sceneRoot.get());
    } else {
      instance.panel->setRadii(radii);
    }

    // Update root size on reconfigure.
    instance.sceneRoot->setSize(w, h);
    if (instance.slideRoot != nullptr) {
      instance.slideRoot->setSize(w, h);
    }

    const float contentLength = currentContentLength();
    const auto panelGeometry =
        shell::dock::computePanelGeometry(cfg, shadowConfig, w, h, instance.barDepth, contentLength);

    // Shadow follows the same shape as the background
    if (instance.shadow != nullptr) {
      const auto shadowOff = shadowDirectionOffset(shadowConfig.direction);
      const auto shadowOffsetX = static_cast<float>(shadowOff.x);
      const auto shadowOffsetY = static_cast<float>(shadowOff.y);
      const RoundedRectStyle shadowStyle = ui::surface_shadow::style(
          shadowConfig, Style::glassTint(glass::Kind::Shape, kDockBackgroundOpacity),
          ui::surface_shadow::Shape{.radius = radii}
      );
      instance.shadow->setStyle(shadowStyle);
      instance.shadow->setZIndex(-1);
      instance.shadow->setPosition(panelGeometry.panelX + shadowOffsetX, panelGeometry.panelY + shadowOffsetY);
      instance.shadow->setSize(panelGeometry.panelW, panelGeometry.panelH);
    }

    // Panel
    instance.restPanel = panelGeometry;
    instance.zoomGrow = {};
    applyPanelPalette(instance, cfg);
    instance.panel->setPosition(panelGeometry.panelX, panelGeometry.panelY);
    instance.panel->setSize(panelGeometry.panelW, panelGeometry.panelH);

    // The viewport follows the visible pill on its main axis and spans the surface on its cross axis,
    // allowing magnified icons to grow away from the screen edge without escaping past the pill ends.
    if (vert) {
      instance.viewport->setPosition(0.0F, panelGeometry.panelY);
      instance.viewport->setSize(w, panelGeometry.panelH);
      instance.row->setPosition(panelGeometry.panelX, 0.0F);
      instance.row->setSize(panelGeometry.panelW, contentLength);
      instance.maxScrollOffset = std::max(0.0F, contentLength - panelGeometry.panelH);
    } else {
      instance.viewport->setPosition(panelGeometry.panelX, 0.0F);
      instance.viewport->setSize(panelGeometry.panelW, h);
      instance.row->setPosition(0.0F, panelGeometry.panelY);
      instance.row->setSize(contentLength, panelGeometry.panelH);
      instance.maxScrollOffset = std::max(0.0F, contentLength - panelGeometry.panelW);
    }
    // The viewport is back at its rest size: the next hover frame grows it again from zero.
    instance.zoomGrow = {0.0F, 0.0F};
    applyDockScrollOffset(instance, cfg);
    instance.row->layout(renderer);
    shell::dock::syncDockItemRestPositions(instance, cfg);
    // The layout put the icons and pill back at rest while the zoom state keeps its scales: re-apply it in this frame,
    // or the icons show rest sizes until the zoom changes (a tap on the launcher rebuilds the dock).
    if (shell::dock::hoverZoomRunning(instance)) {
      (void)shell::dock::updateHoverZoom(instance, instance.snapshot, 0.0F, true);
    }

    // Every dock can slide away: the overview sends it off even with auto-hide off.
    const auto hiddenDelta = shell::dock::computeHiddenSlideDelta(cfg, shadowConfig, w, h, panelGeometry);
    instance.slideHiddenDx = hiddenDelta.first;
    instance.slideHiddenDy = hiddenDelta.second;
    if (instance.compositorSlide && !instance.compositorSliding && instance.hideOpacity < 0.02F
        && instance.dsk != nullptr) {
      instance.dsk->set(
          DskSurfaceClient::Property::Translate, {instance.slideHiddenDx, instance.slideHiddenDy, 0.0, 0.0}
      );
    }
    syncDockSlideLayerTransform(instance, cfg);
    syncDockAutoHideInputRegion(instance, cfg, panelGeometry);

    applyDockCompositorBlur(instance, cfg);

    // Palette reactivity.
    instance.paletteConn = paletteChanged().connect([inst = &instance] {
      applyPanelPalette(*inst, inst->config);
      if (inst->surface)
        inst->surface->requestRedraw();
    });
    instance.glassConn = Style::glassChanged().connect([inst = &instance] {
      applyPanelPalette(*inst, inst->config);
      applyDockCompositorBlur(*inst, inst->config);
      inst->surface->requestRedraw();
    });

    if (callbacks.updateVisuals) {
      callbacks.updateVisuals(instance);
    }
  }

  void applyPanelPalette(DockInstance& instance, const DockSettings& cfg) {
    if (instance.panel == nullptr)
      return;
    if (instance.shape != nullptr && instance.dsk->hasGlassRoles() && cfg.compositorBlur) {
      instance.shape->set(DskSurfaceClient::Property::Role, DskSurfaceClient::roleValue(glass::Role::Dock));
      if (instance.sceneRoot != nullptr) {
        instance.glassInk.show(*instance.sceneRoot, glass::Role::Dock);
      }
      instance.panel->setFill(clearColorSpec());
      return;
    }
    const bool liquid = instance.dsk != nullptr && instance.dsk->hasLiquidProperty() && !Style::reduceTransparency();
    const bool compositorTint = liquid && instance.dsk->hasTintProperty() && cfg.compositorBlur && Style::compositorDrawsTint();
    if (instance.sceneRoot != nullptr) {
      instance.sceneRoot->setInkLift(std::nullopt);
      applyIslandTone(*instance.sceneRoot);
    }
    const Node* root = instance.sceneRoot.get();
    if (instance.shape != nullptr) {
      sendPlainGlass(*instance.shape, *instance.dsk, Style::islandGlass(), liquid, compositorTint, root);
    } else if (liquid) {
      sendPlainGlass(*instance.dsk, *instance.dsk, Style::islandGlass(), true, compositorTint, root);
    }
    // The compositor draws the tint (dsk v9): the dock paints no material fill.
    const float opacity = compositorTint ? 0.0F
        : liquid                         ? Style::islandGlass().tint
                                         : Style::glassTint(glass::Kind::Shape, kDockBackgroundOpacity);
    instance.panel->setFill(colorSpecFromRole(materialRole(), opacity));
    instance.panel->setBorder(colorSpecFromRole(ColorRole::Stroke), 0.0F);
  }

  void resizeSurface(DockInstance& instance, const DockSettings& cfg, const ShadowStyle&shadowConfig) {
    if (instance.surface == nullptr) {
      return;
    }

    const bool vertical = shell::dock::isVerticalEdge(cfg.position);
    const std::uint32_t currentMain = vertical ? instance.surface->height() : instance.surface->width();
    const auto surfaceGeometry = shell::dock::dockBufferedSurfaceGeometry(
        cfg, shadowConfig, instance.items.size() + shell::dock::dockLauncherButtonCount(cfg) + instance.trashCells(),
        currentMain, instance.fractionalScale, instance.outputLogicalWidth, instance.outputLogicalHeight,
        instance.separatorCount(), shell::dock::dockGlyphCells(cfg, instance.trashCells()), instance.barDepth
    );

    if (instance.surface->width() != surfaceGeometry.surfaceW
        || instance.surface->height() != surfaceGeometry.surfaceH) {
      if (instance.requestedSurfaceW != 0
          && (instance.requestedSurfaceW != surfaceGeometry.surfaceW
              || instance.requestedSurfaceH != surfaceGeometry.surfaceH)) {
        instance.requestedSurfaceW = surfaceGeometry.surfaceW;
        instance.requestedSurfaceH = surfaceGeometry.surfaceH;
        if (!instance.awaitingResizeConfigure) {
          instance.awaitingResizeConfigure = true;
          instance.surface->holdRender(true);
        }
      }
      instance.surface->requestSize(surfaceGeometry.surfaceW, surfaceGeometry.surfaceH);
    }
  }

  namespace {
    // The compositor moves the input region with the surface, so an auto-hidden dock rests at its place with its content
    // slid away inside: the strip that shows it again stays on the screen edge. One that stepped aside takes no input.
    void restHiddenDockInPlace(DockInstance& inst) {
      if (!inst.compositorSlide || inst.compositorSliding || inst.hideOpacity >= 0.02F || inst.dsk == nullptr
          || inst.visibility.aside() || shell::chromeReservesEdge(inst.config.hide)) {
        return;
      }
      inst.compositorSlide = false;
      inst.dsk->set(DskSurfaceClient::Property::Translate, {});
      syncDockSlideLayerTransform(inst, inst.config);
    }

    bool slideDockOnCompositor(DockInstance& inst, bool visible) {
      using Property = DskSurfaceClient::Property;
      using Curve = DskSurfaceClient::Curve;
      const auto& motion = MotionService::instance();
      const bool can = inst.dsk != nullptr && inst.surface != nullptr && motion.enabled() && !motion.reduced();
      if (!can) {
        if (inst.compositorSlide) {
          inst.compositorSlide = false;
          inst.compositorSliding = false;
          if (inst.dsk != nullptr) {
            inst.dsk->set(Property::Translate, {});
          }
          syncDockSlideLayerTransform(inst, inst.config);
        }
        return false;
      }
      if (const auto running = inst.visibility.slideAnim(); running.has_value() && *running != 0) {
        inst.animations.cancel(*running);
      }
      if (!inst.compositorSlide) {
        const double t = 1.0 - inst.hideOpacity;
        inst.dsk->set(Property::Translate, {inst.slideHiddenDx * t, inst.slideHiddenDy * t, 0.0, 0.0});
        inst.compositorSlide = true;
        syncDockSlideLayerTransform(inst, inst.config);
      }
      if (inst.compositorSliding && inst.compositorSlideTarget == visible) {
        return true;
      }
      inst.compositorSliding = true;
      inst.compositorSlideTarget = visible;
      if (visible) {
        const bool wasVisible = inst.hideOpacity > 0.02F;
        inst.hideOpacity = 1.0F;
        if (!wasVisible && inst.visibilityChanged) {
          inst.visibilityChanged();
        }
      }
      const double t = visible ? 0.0 : 1.0;
      inst.dsk->animate(
          Property::Translate, visible ? Curve::SpringPage : Curve::SpringClose,
          {inst.slideHiddenDx * t, inst.slideHiddenDy * t, 0.0, 0.0},
          [instPtr = &inst, visible](DskSurfaceClient::EndReason reason) {
            if (reason != DskSurfaceClient::EndReason::Finished) {
              return;
            }
            instPtr->compositorSliding = false;
            const bool wasVisible = instPtr->hideOpacity > 0.02F;
            instPtr->hideOpacity = visible ? 1.0F : 0.0F;
            instPtr->visibility.apply(DockVisibility::SlideEnded{});
            if (wasVisible != (instPtr->hideOpacity > 0.02F) && instPtr->visibilityChanged) {
              instPtr->visibilityChanged();
            }
            if (!visible) {
              restHiddenDockInPlace(*instPtr);
              applyDockCompositorBlur(*instPtr, instPtr->config);
              if (instPtr->surface != nullptr) {
                instPtr->surface->requestRedraw();
              }
            }
          }
      );
      inst.visibility.apply(DockVisibility::SlideStarted{.anim = 0, .target = visible ? 1.0F : 0.0F});
      applyDockCompositorBlur(inst, inst.config);
      inst.surface->requestRedraw();
      return true;
    }
  } // namespace

  void animateDockHide(DockInstance& inst, bool visible) {
    if (inst.visibility.following()) {
      return;
    }
    if (slideDockOnCompositor(inst, visible)) {
      return;
    }
    const AnimationManager::Id anim = inst.animations.driveReveal(
        inst.visibility.slideAnim().value_or(0), inst.hideOpacity, visible, visible ? dockShowSpring() : dockHideSpring(),
        std::max(std::abs(inst.slideHiddenDx), std::abs(inst.slideHiddenDy)),
        [&inst](float v) {
          const bool wasVisible = inst.hideOpacity > 0.02F;
          inst.hideOpacity = std::clamp(v, 0.0F, 1.0F);
          if (wasVisible != (inst.hideOpacity > 0.02F) && inst.visibilityChanged) inst.visibilityChanged();
          syncDockSlideLayerTransform(inst, inst.config);
          applyDockCompositorBlur(inst, inst.config);
        },
        [&inst] { inst.visibility.apply(DockVisibility::SlideEnded{}); }
    );
    inst.visibility.apply(DockVisibility::SlideStarted{.anim = anim, .target = visible ? 1.0F : 0.0F});
  }

  void revealAutoHideDock(DockInstance& inst) {
    const auto& cfg = inst.config;
    if (shell::chromeReservesEdge(cfg.hide) || inst.surface == nullptr || inst.slideRoot == nullptr) {
      return;
    }

    constexpr float kSettledThreshold = 0.999F;
    const float current = inst.hideOpacity;
    if (current >= kSettledThreshold && !inst.visibility.slideAnim().has_value() && !inst.compositorSliding) {
      syncDockAutoHideInputRegion(inst, cfg, inst.restPanel);
      inst.surface->requestRedraw();
      return;
    }

    animateDockHide(inst, true);
    syncDockAutoHideInputRegion(inst, cfg, inst.restPanel);
    inst.surface->requestRedraw();
  }

  void startHideFadeOut(DockInstance& inst) {
    // xdg tooltips are not parent-transformed with the slide; destroy immediately
    // so they cannot remain pinned after auto-hide starts (#4177).
    TooltipManager::instance().forceDestroy();
    animateDockHide(inst, false);
    syncDockAutoHideInputRegion(inst, inst.config, inst.restPanel);
    if (inst.surface) {
      inst.surface->requestRedraw();
    }
  }

  void followOverviewGesture(DockInstance& inst, float progress) {
    if (!inst.visibility.following()) {
      TooltipManager::instance().forceDestroy();
      if (inst.compositorSlide) {
        if (inst.compositorSliding && !inst.compositorSlideTarget) {
          inst.hideOpacity = 0.0F;
        }
        inst.compositorSlide = false;
        inst.compositorSliding = false;
        if (inst.dsk != nullptr) {
          inst.dsk->set(DskSurfaceClient::Property::Translate, {});
        }
      }
      // What the dock shows with the overview closed: an auto-hide dock stays as it was, a fixed one is shown.
      const bool autoHiding = !shell::chromeReservesEdge(inst.config.hide);
      const float rest = autoHiding && !inst.visibility.aside() ? inst.hideOpacity
                         : autoHiding                           ? 0.0F
                                                                : 1.0F;
      if (const auto running = inst.visibility.apply(DockVisibility::FollowBegan{.rest = rest}).cancel) {
        inst.animations.cancel(*running);
      }
      syncDockAutoHideInputRegion(inst, inst.config, inst.restPanel);
    }
    inst.hideOpacity = *inst.visibility.followRest() * (1.0F - std::clamp(progress, 0.0F, 1.0F));
    if (inst.visibilityChanged && (progress == 0.0F || progress == 1.0F)) inst.visibilityChanged();
    syncDockSlideLayerTransform(inst, inst.config);
    applyDockCompositorBlur(inst, inst.config);
    if (inst.surface) {
      inst.surface->requestRedraw();
    }
  }

  void setOverviewSteppedAside(DockInstance& inst, bool aside) {
    if (!inst.visibility.apply(DockVisibility::OverviewSet{.aside = aside}).accepted) {
      return;
    }
    if (aside) {
      startHideFadeOut(inst);
      return;
    }
    // Back to the auto-hide state: an auto-hide dock stays away unless chromeShown wants it visible.
    syncDockAutoHideInputRegion(inst, inst.config, inst.restPanel);
    if (shell::chromeReservesEdge(inst.config.hide)) {
      animateDockHide(inst, true);
    } else {
      restHiddenDockInPlace(inst);
    }
    if (inst.surface) {
      inst.surface->requestRedraw();
    }
  }

  ChromeRect dockRestPanelRect(const DockInstance& instance, const ShadowStyle&shadowConfig) {
    const DockSettings& cfg = instance.config;
    const std::size_t appCount = instance.surface == nullptr ? cfg.pinned.size() : instance.items.size();
    auto geometry = shell::dock::computeSurfaceGeometry(
        cfg, shadowConfig, appCount + shell::dock::dockLauncherButtonCount(cfg) + instance.trashCells(),
        instance.fractionalScale, instance.outputLogicalWidth, instance.outputLogicalHeight,
        instance.separatorCount(), shell::dock::dockGlyphCells(cfg, instance.trashCells())
    );
    standPastBars(geometry, cfg, instance.barDepth);
    const auto outW = static_cast<float>(instance.outputLogicalWidth);
    const auto outH = static_cast<float>(instance.outputLogicalHeight);
    const auto surfW = static_cast<float>(
        instance.surface != nullptr && instance.surface->width() > 0 ? instance.surface->width() : geometry.surfaceW
    );
    const auto surfH = static_cast<float>(
        instance.surface != nullptr && instance.surface->height() > 0 ? instance.surface->height() : geometry.surfaceH
    );
    float originX = 0.0F;
    float originY = 0.0F;
    if (shell::dock::isVerticalEdge(cfg.position)) {
      originY = (outH - surfH) * 0.5F;
      originX = cfg.position == DockEdge::Right ? outW - static_cast<float>(geometry.marginRight) - surfW
                                                : static_cast<float>(geometry.marginLeft);
    } else {
      originX = (outW - surfW) * 0.5F;
      originY = cfg.position == DockEdge::Bottom ? outH - static_cast<float>(geometry.marginBottom) - surfH
                                                 : static_cast<float>(geometry.marginTop);
    }
    const auto contentLength = static_cast<float>(shell::dock::dockContentSize(
        cfg, appCount + shell::dock::dockLauncherButtonCount(cfg) + instance.trashCells(), instance.separatorCount(),
        shell::dock::dockGlyphCells(cfg, instance.trashCells())
    ));
    const DockPanelGeometry panel = instance.restPanel.panelW > 0.0F && instance.restPanel.panelH > 0.0F
        ? instance.restPanel
        : shell::dock::computePanelGeometry(cfg, shadowConfig, surfW, surfH, instance.barDepth, contentLength);
    return {
        .x = originX + panel.panelX,
        .y = originY + panel.panelY,
        .width = panel.panelW,
        .height = panel.panelH,
    };
  }

  bool dockShouldShow(
      const DockInstance& instance, const CompositorPlatform& platform,
      const ShadowStyle&shadowConfig, bool held
  ) {
    const bool overview =
        platform.hasOverviewState() && platform.isOverviewOpen() && !platform.overviewStepsChromeAside();
    const bool covered = instance.config.hide == ChromeHiding::WhenCovered
        && chromeCovered(dockRestPanelRect(instance, shadowConfig), chromeWindowRects(platform, instance.output));
    return chromeShown(
        instance.config.hide,
        ChromeHidingFacts{
            .covered = covered,
            .pointerInside = instance.pointerInside || instance.heldFromBar,
            .held = held || instance.keyboardHeld,
            .overview = overview,
        }
    );
  }

} // namespace shell::dock
