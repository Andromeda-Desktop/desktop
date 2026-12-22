#include "shell/dock/dock_instance.h"
#include "core/input/pointer_axis.h"
#include "core/input/cursor_shape.h"

#include "compositors/compositor_platform.h"
#include "config/config_service.h"
#include "core/ui_phase.h"
#include "render/core/render_styles.h"
#include "render/render_context.h"
#include "render/scene/input_area.h"
#include "render/scene/node.h"
#include "shell/dock/dock_geometry.h"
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

    [[nodiscard]] bool dockUsesSlideAutoHide(const DockConfig& cfg, const DockInstance& instance) noexcept {
      if (cfg.smartAutoHide) {
        return !instance.smartAutoHidePinnedVisible;
      }
      return cfg.autoHide;
    }

    [[nodiscard]] bool dockUsesAnyAutoHide(const DockConfig& cfg) noexcept { return cfg.autoHide || cfg.smartAutoHide; }

    void applyDockScrollOffset(DockInstance& instance, const DockConfig& cfg) {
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

  void prepareFrame(
      DockInstance& instance, DockInstanceDependencies deps, const DockInstanceCallbacks& callbacks, bool needsUpdate,
      bool needsLayout
  ) {
    if (instance.surface == nullptr) {
      return;
    }

    const auto width = instance.surface->width();
    const auto height = instance.surface->height();
    if (width == 0 || height == 0) {
      return;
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
      }
      buildScene(instance, deps, callbacks);
    } else if (needsUpdate && callbacks.updateVisuals) {
      callbacks.updateVisuals(instance);
    }
  }

  void syncDockSlideLayerTransform(DockInstance& instance, const DockConfig& cfg) {
    if (instance.slideRoot == nullptr) {
      return;
    }
    if (dockUsesSlideAutoHide(cfg, instance) || instance.hideOpacity < 0.999F) {
      const float t = 1.0F - instance.hideOpacity;
      instance.slideRoot->setPosition(instance.slideHiddenDx * t, instance.slideHiddenDy * t);
    } else {
      instance.slideRoot->setPosition(0.0F, 0.0F);
    }
  }

  // Match the bar: while slid away use the edge strip (or full surface when pinned/hovered).
  // Never hit-test the slide-translated panel — that goes off-surface when smart_auto_hide
  // flips to pinned before hideOpacity recovers (dock rebuild on a new window).
  void
  syncDockAutoHideInputRegion(DockInstance& instance, const DockConfig& cfg, DockPanelGeometry panelGeometry) {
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

    if (!dockUsesAnyAutoHide(cfg)) {
      instance.surface->setInputRegion(
          shell::dock::computeInputRegion(cfg, panelGeometry, surfW, surfH, false, instance.fractionalScale)
      );
      return;
    }

    const bool fullSurface = instance.pointerInside || (cfg.smartAutoHide && instance.smartAutoHidePinnedVisible);
    if (fullSurface) {
      instance.surface->setInputRegion({InputRect{0, 0, surfW, surfH}});
      return;
    }
    instance.surface->setInputRegion(
        shell::dock::computeInputRegion(cfg, DockPanelGeometry{}, surfW, surfH, true, instance.fractionalScale)
    );
  }

  // The hide spring calls this every frame; send only a changed clip. An empty clip hides the shape.
  void setDockShapeClip(DockInstance& instance, const DockConfig& cfg, const DskSurfaceClient::Value& clip) {
    if (instance.shapeClip == clip) {
      return;
    }
    instance.shapeClip = clip;
    instance.shape->set(DskSurfaceClient::Property::Clip, clip);
    const auto concave = dockConcaveShape(cfg);
    // One radius per shape: the convex corners'. The concave corners face the screen edge.
    int edge = 0;
    double flare = 0.0;
    double radius = concave.radii.tl;
    if (concave.corners.bl == CornerShape::Concave && concave.corners.br == CornerShape::Concave) {
      edge = 3;
      flare = concave.logicalInset.left;
    } else if (concave.corners.tl == CornerShape::Concave && concave.corners.tr == CornerShape::Concave) {
      edge = 1;
      flare = concave.logicalInset.left;
      radius = concave.radii.bl;
    } else if (concave.corners.tl == CornerShape::Concave && concave.corners.bl == CornerShape::Concave) {
      edge = 4;
      flare = concave.logicalInset.top;
      radius = concave.radii.tr;
    } else if (concave.corners.tr == CornerShape::Concave && concave.corners.br == CornerShape::Concave) {
      edge = 2;
      flare = concave.logicalInset.top;
    }
    instance.shape->set(DskSurfaceClient::Property::Radius, {std::min({radius, clip[2] * 0.5, clip[3] * 0.5}), 0.0, 0.0, 0.0});
    instance.shape->set(DskSurfaceClient::Property::Join, {static_cast<double>(edge), flare, 0.0, 0.0});
  }

  void applyDockZoomGrow(DockInstance& instance, const DockConfig& cfg, float start, float end) {
    if (instance.panel == nullptr || instance.viewport == nullptr
        || (start == instance.zoomGrow[0] && end == instance.zoomGrow[1])) {
      return;
    }
    const float shiftStart = start - instance.zoomGrow[0];
    instance.zoomGrow = {start, end};
    const bool vert = shell::dock::isVerticalEdge(cfg.position);
    const auto concave = dockConcaveShape(cfg);
    DockPanelGeometry grown = instance.restPanel;
    if (vert) {
      grown.panelY -= start;
      grown.panelH += start + end;
    } else {
      grown.panelX -= start;
      grown.panelW += start + end;
    }
    // The hover tick owns these sizes: setFrameSize, since a layout of slideRoot would put the row items back at rest.
    const float panelW = grown.panelW + concave.logicalInset.left + concave.logicalInset.right;
    const float panelH = grown.panelH + concave.logicalInset.top + concave.logicalInset.bottom;
    instance.panel->setPosition(grown.panelX - concave.logicalInset.left, grown.panelY - concave.logicalInset.top);
    instance.panel->setFrameSize(panelW, panelH);
    if (instance.shadow != nullptr) {
      instance.shadow->setPosition(
          instance.shadow->x() - (vert ? 0.0F : shiftStart), instance.shadow->y() - (vert ? shiftStart : 0.0F)
      );
      instance.shadow->setFrameSize(panelW, panelH);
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
    bool dockGlassVisible(const DockInstance& instance, const DockConfig& cfg) {
      return cfg.compositorBlur && instance.hideOpacity >= 0.02F;
    }
  }

  void applyDockCompositorBlur(DockInstance& instance, const DockConfig& cfg) {
    if (instance.surface == nullptr) {
      return;
    }
    // Compositor blur is independent of scene opacity — clear it while auto-hide
    // has faded the dock out so a transparent buffer does not leave a blur halo.
    const bool visible = dockGlassVisible(instance, cfg);
    if (instance.dsk != nullptr) {
      instance.dsk->setBackdropProbe(
          visible && !instance.dsk->hasGlassRoles() && adaptiveLiquid(instance.dsk->hasTintProperty())
      );
    }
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
    const auto concave = dockConcaveShape(cfg);
    float absX = 0.0F;
    float absY = 0.0F;
    Node::absolutePosition(instance.panel, absX, absY);

    const float insetL = concave.logicalInset.left;
    const float insetT = concave.logicalInset.top;
    const float insetR = concave.logicalInset.right;
    const float insetB = concave.logicalInset.bottom;
    const double x = absX + insetL;
    const double y = absY + insetT;
    const double w = instance.panel->width() - insetL - insetR;
    const double h = instance.panel->height() - insetT - insetB;
    if (instance.shape != nullptr) {
      // Unrounded: the compositor draws the shape's edge and rim at the sub-pixel place of the panel's own border.
      setDockShapeClip(instance, cfg, {x, y, w, h});
      return;
    }
    // Without dsk shapes: the card owner sends the region.
    instance.surface->setGlassCard(GlassCard{
        .rect = {static_cast<float>(x), static_cast<float>(y), static_cast<float>(w), static_cast<float>(h)},
        .radius = glassCorners(concave.corners, concave.radii, static_cast<float>(std::min(w, h)) * 0.5F, false),
    });
  }


  void buildScene(DockInstance& instance, DockInstanceDependencies deps, const DockInstanceCallbacks& callbacks) {
    uiAssertNotRendering("shell::dock::buildScene");
    if (instance.surface == nullptr) {
      return;
    }
    if (instance.dsk == nullptr) {
      instance.dsk = instance.surface->dsk();
      if (instance.dsk != nullptr && !instance.dsk->hasShapeLuminance()) {
        instance.dsk->setOnLuminance([inst = &instance](float value) {
          if (dockGlassVisible(*inst, inst->config) && adaptiveLiquid(true)
              && inst->liquidAppearance.sample({value, value, value})) {
            applyPanelPalette(*inst, inst->config);
            inst->surface->requestRedraw();
          }
        });
      }
    }
    if (instance.dsk != nullptr && instance.dsk->hasShapes() && instance.shape == nullptr) {
      instance.shape = std::make_unique<DskShapeClient>(*instance.dsk);
      instance.shape->setOnLuminance([inst = &instance](glass::BackdropSample sample) {
        if (dockGlassVisible(*inst, inst->config) && adaptiveLiquid(true) && inst->liquidAppearance.sample(sample)) {
          applyPanelPalette(*inst, inst->config);
          inst->surface->requestRedraw();
        }
      });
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

    const auto& shadowConfig = deps.config.config().shell.shadow;
    const auto panelGeometry = shell::dock::computePanelGeometry(cfg, shadowConfig, w, h);
    const auto concave = shell::dock::dockConcaveShape(cfg);
    if (instance.shape != nullptr) {
      // Level 1 = the float plane (tokens elevation.e2), as the bar islands.
      const bool shadow = ui::surface_shadow::enabled(cfg.shadow, shadowConfig);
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
      if (instance.shape == nullptr && ui::surface_shadow::enabled(cfg.shadow, shadowConfig)) {
        instance.shadow = static_cast<Box*>(instance.slideRoot->addChild(ui::box()));
      }

      // Panel background (icons render as a sibling so magnification can extend past the capsule).
      instance.panel = static_cast<Box*>(instance.slideRoot->addChild(
          ui::box({
              .configure = [concave](Box& box) {
                box.setCornerShapes(concave.corners);
                box.setLogicalInset(concave.logicalInset);
                box.setRadii(concave.radii);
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

        inst->scrollOffset += data.scrollDelta(Style::scrollWheelStep);
        applyDockScrollOffset(*inst, dockConfig);
        shell::dock::applyDockOverflowEnds(*inst, dockConfig);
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

      if (dockUsesAnyAutoHide(cfg)) {
        instance.smartAutoHidePinnedVisible =
            cfg.smartAutoHide && smartAutoHideWantsPinnedVisible(deps.platform, instance.output);
        instance.slideRoot->setOpacity(1.0F);
        const bool startHidden =
            instance.visibility.aside() || (cfg.smartAutoHide ? !instance.smartAutoHidePinnedVisible : cfg.autoHide);
        instance.hideOpacity = startHidden ? 0.0F : 1.0F;
      } else if (instance.transitionArrival) {
        instance.slideRoot->setOpacity(1.0F);
        instance.hideOpacity = instance.visibility.aside() ? 0.0F : 1.0F;
      } else {
        instance.slideRoot->setOpacity(0.0F);
        instance.hideOpacity = instance.visibility.aside() ? 0.0F : 1.0F;
        instance.animations.animateSpatial(
            0.0F, 1.0F, Style::spring(Tokens::springFade),
            [slide = instance.slideRoot](float v) { slide->setOpacity(v); }, {}, instance.slideRoot
        );
      }

      instance.surface->setSceneRoot(instance.sceneRoot.get());
    } else {
      // Update corner shapes/radii/inset on reconfigure.
      instance.panel->setCornerShapes(concave.corners);
      instance.panel->setLogicalInset(concave.logicalInset);
      instance.panel->setRadii(concave.radii);
    }

    // Update root size on reconfigure.
    instance.sceneRoot->setSize(w, h);
    if (instance.slideRoot != nullptr) {
      instance.slideRoot->setSize(w, h);
    }

    // Shadow follows the same shape as the background
    if (instance.shadow != nullptr) {
      const auto shadowOff = shadowDirectionOffset(shadowConfig.direction);
      const auto shadowOffsetX = static_cast<float>(shadowOff.x);
      const auto shadowOffsetY = static_cast<float>(shadowOff.y);
      const RoundedRectStyle shadowStyle = ui::surface_shadow::style(
          shadowConfig, Style::glassTint(glass::Kind::Shape, cfg.backgroundOpacity),
          ui::surface_shadow::Shape{
              .corners = concave.corners, .logicalInset = concave.logicalInset, .radius = concave.radii
          }
      );
      instance.shadow->setStyle(shadowStyle);
      instance.shadow->setZIndex(-1);
      instance.shadow->setPosition(
          panelGeometry.panelX - concave.logicalInset.left + shadowOffsetX,
          panelGeometry.panelY - concave.logicalInset.top + shadowOffsetY
      );
      instance.shadow->setSize(
          panelGeometry.panelW + concave.logicalInset.left + concave.logicalInset.right,
          panelGeometry.panelH + concave.logicalInset.top + concave.logicalInset.bottom
      );
    }

    // Panel
    instance.restPanel = panelGeometry;
    instance.zoomGrow = {};
    applyPanelPalette(instance, cfg);
    instance.panel->setPosition(
        panelGeometry.panelX - concave.logicalInset.left, panelGeometry.panelY - concave.logicalInset.top
    );
    instance.panel->setSize(
        panelGeometry.panelW + concave.logicalInset.left + concave.logicalInset.right,
        panelGeometry.panelH + concave.logicalInset.top + concave.logicalInset.bottom
    );

    // The viewport follows the visible pill on its main axis and spans the surface on its cross axis,
    // allowing magnified icons to grow away from the screen edge without escaping past the pill ends.
    const auto contentLength = static_cast<float>(
        shell::dock::dockContentSize(cfg, instance.items.size() + shell::dock::dockLauncherButtonCount(cfg) + instance.trashCells(),
        instance.separatorCount(), shell::dock::dockGlyphCells(cfg, instance.trashCells()))
    );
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
    if (instance.hoverPointerValid || instance.hoverAmount > 0.0F) {
      (void)shell::dock::updateHoverZoom(instance, instance.snapshot, 0.0F, true);
    }

    // Every dock can slide away: the overview sends it off even with auto-hide off.
    const auto hiddenDelta = shell::dock::computeHiddenSlideDelta(cfg, shadowConfig, w, h, panelGeometry);
    instance.slideHiddenDx = hiddenDelta.first;
    instance.slideHiddenDy = hiddenDelta.second;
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

  void applyPanelPalette(DockInstance& instance, const DockConfig& cfg) {
    if (instance.panel == nullptr)
      return;
    if (instance.shape != nullptr && instance.dsk->hasGlassRoles() && cfg.compositorBlur) {
      instance.shape->set(DskSurfaceClient::Property::Role, DskSurfaceClient::roleValue(glass::Role::Dock));
      if (instance.sceneRoot != nullptr) {
        instance.glassInk.show(*instance.sceneRoot, glass::Role::Dock);
      }
      instance.panel->setFill(clearColorSpec());
      instance.panel->setBorder(cfg.border, cfg.borderWidth);
      return;
    }
    const bool liquid = instance.dsk != nullptr && instance.dsk->hasLiquidProperty() && !Style::reduceTransparency();
    const bool compositorTint = liquid && instance.dsk->hasTintProperty() && cfg.compositorBlur && Style::compositorDrawsTint();
    auto& appearance = instance.liquidAppearance;
    if (!adaptiveLiquid(compositorTint)) {
      appearance.reset();
    }
    if (instance.sceneRoot != nullptr) {
      appearance.apply(*instance.sceneRoot);
    }
    if (instance.shape != nullptr) {
      appearance.send(*instance.shape, *instance.dsk, liquid, compositorTint, instance.sceneRoot.get());
    } else if (instance.dsk != nullptr && instance.dsk->hasLiquidProperty()) {
      appearance.send(*instance.dsk, *instance.dsk, liquid, compositorTint, instance.sceneRoot.get());
    }
    // The compositor draws the tint (dsk v9): the dock paints no material fill.
    const float opacity = compositorTint ? 0.0F
        : liquid                         ? Style::islandGlass().tint
                                         : Style::glassTint(glass::Kind::Shape, cfg.backgroundOpacity);
    instance.panel->setFill(colorSpecFromRole(materialRole(), opacity));
    instance.panel->setBorder(cfg.border, cfg.borderWidth);
  }

  void resizeSurface(DockInstance& instance, const DockConfig& cfg, const ShellConfig::ShadowConfig& shadowConfig) {
    if (instance.surface == nullptr) {
      return;
    }

    const auto surfaceGeometry = shell::dock::computeSurfaceGeometry(
        cfg, shadowConfig, instance.items.size() + shell::dock::dockLauncherButtonCount(cfg) + instance.trashCells(),
        instance.fractionalScale, instance.outputLogicalWidth, instance.outputLogicalHeight,
        instance.separatorCount(), shell::dock::dockGlyphCells(cfg, instance.trashCells())
    );

    if (instance.surface->width() != surfaceGeometry.surfaceW
        || instance.surface->height() != surfaceGeometry.surfaceH) {
      instance.surface->requestSize(surfaceGeometry.surfaceW, surfaceGeometry.surfaceH);
    }
  }

  void animateDockHide(DockInstance& inst, float target) {
    if (inst.visibility.following()) {
      return;
    }
    const desk::motion::SpringConfig spring = target > 0.5F ? dockShowSpring() : dockHideSpring();
    const std::optional<AnimationManager::Id> running = inst.visibility.slideAnim();
    AnimationManager::Id anim = 0;
    if (running.has_value() && inst.animations.retarget(*running, target, spring)) {
      anim = *running;
    } else {
      if (running.has_value()) {
        inst.animations.cancel(*running);
      }
      anim = inst.animations.animateSpatial(
          inst.hideOpacity, target, spring,
          [&inst](float v) {
            const bool wasVisible = inst.hideOpacity > 0.02F;
            inst.hideOpacity = std::clamp(v, 0.0F, 1.0F);
            if (wasVisible != (inst.hideOpacity > 0.02F) && inst.visibilityChanged) inst.visibilityChanged();
            syncDockSlideLayerTransform(inst, inst.config);
            applyDockCompositorBlur(inst, inst.config);
          },
          [&inst] { inst.visibility.apply(DockVisibility::SlideEnded{}); }
      );
    }
    inst.visibility.apply(DockVisibility::SlideStarted{.anim = anim, .target = target});
  }

  void revealAutoHideDock(DockInstance& inst) {
    const auto& cfg = inst.config;
    if (!dockUsesAnyAutoHide(cfg) || inst.surface == nullptr || inst.slideRoot == nullptr) {
      return;
    }

    constexpr float kSettledThreshold = 0.999F;
    const float current = inst.hideOpacity;
    if (current >= kSettledThreshold && !inst.visibility.slideAnim().has_value()) {
      syncDockAutoHideInputRegion(inst, cfg, inst.restPanel);
      inst.surface->requestRedraw();
      return;
    }

    animateDockHide(inst, 1.0F);
    syncDockAutoHideInputRegion(inst, cfg, inst.restPanel);
    inst.surface->requestRedraw();
  }

  void startHideFadeOut(DockInstance& inst) {
    // xdg tooltips are not parent-transformed with the slide; destroy immediately
    // so they cannot remain pinned after auto-hide starts (#4177).
    TooltipManager::instance().forceDestroy();
    animateDockHide(inst, 0.0F);
    syncDockAutoHideInputRegion(inst, inst.config, inst.restPanel);
    if (inst.surface) {
      inst.surface->requestRedraw();
    }
  }

  void followOverviewGesture(DockInstance& inst, float progress) {
    if (!inst.visibility.following()) {
      TooltipManager::instance().forceDestroy();
      // What the dock shows with the overview closed: an auto-hide dock stays as it was, a fixed one is shown.
      const float rest = dockUsesAnyAutoHide(inst.config) && !inst.visibility.aside() ? inst.hideOpacity
                         : dockUsesAnyAutoHide(inst.config)                           ? 0.0F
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
    // Back to the auto-hide state: an auto-hide dock stays away until hovered or smart auto-hide pins it.
    syncDockAutoHideInputRegion(inst, inst.config, inst.restPanel);
    if (!dockUsesAnyAutoHide(inst.config)) {
      animateDockHide(inst, 1.0F);
    }
    if (inst.surface) {
      inst.surface->requestRedraw();
    }
  }

  static bool workspaceKeyMatchesAssignment(std::string_view assignmentKey, const Workspace& workspace) {
    if (assignmentKey.empty()) {
      return false;
    }
    if (!workspace.id.empty() && assignmentKey == workspace.id) {
      return true;
    }
    if (!workspace.name.empty() && assignmentKey == workspace.name) {
      return true;
    }
    return workspace.index > 0 && assignmentKey == std::to_string(workspace.index);
  }

  bool activeWorkspaceHasWindows(const CompositorPlatform& platform, wl_output* output) {
    const auto workspaces = platform.workspaces(output);
    const auto active = std::ranges::find_if(workspaces, [](const Workspace& w) { return w.active; });
    if (active == workspaces.end()) {
      return false;
    }
    const auto assignments = platform.workspaceWindowAssignments(output);
    for (const auto& assignment : assignments) {
      if (assignment.minimizeState.has_value() && assignment.minimizeState->minimized) {
        continue;
      }
      if (workspaceKeyMatchesAssignment(assignment.workspaceKey, *active)) {
        return true;
      }
    }
    if (!assignments.empty()) {
      return false;
    }
    if (platform.hasUnminimizedToplevels(output) == false) {
      return false;
    }
    return active->occupied;
  }

  bool smartAutoHideWantsPinnedVisible(const CompositorPlatform& platform, wl_output* output) {
    // The Andromeda overview sends the dock away instead (setOverviewSteppedAside).
    if (platform.hasOverviewState() && platform.isOverviewOpen() && !platform.overviewStepsChromeAside()) {
      return true;
    }
    return !activeWorkspaceHasWindows(platform, output);
  }

} // namespace shell::dock
