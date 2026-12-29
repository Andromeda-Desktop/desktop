#include "config/change.h"

#include "config/config.h"
#include "settings/identity.h"

#include <algorithm>
#include <string_view>
#include <tuple>

namespace andromeda {
  namespace {

    const OutputRule* findOutputRule(const Config& config, const std::string& name) {
      const auto rule = std::ranges::find_if(config.outputs, [&](const OutputRule& candidate) {
        return outputNamesEqual(candidate.name, name);
      });
      return rule != config.outputs.end() ? &*rule : nullptr;
    }

    bool outputRuleNamesChanged(const Config& before, const Config& after) {
      if (before.outputs.size() != after.outputs.size()) {
        return true;
      }
      return std::ranges::any_of(before.outputs, [&](const OutputRule& rule) {
        return findOutputRule(after, rule.name) == nullptr;
      });
    }

    template <typename Equal> bool outputProjectionChanged(const Config& before, const Config& after, Equal equal) {
      for (const OutputRule& rule : before.outputs) {
        if (!equal(&rule, findOutputRule(after, rule.name))) {
          return true;
        }
      }
      for (const OutputRule& rule : after.outputs) {
        if (findOutputRule(before, rule.name) == nullptr && !equal(nullptr, &rule)) {
          return true;
        }
      }
      return false;
    }

    bool sameOutputState(const OutputRule* before, const OutputRule* after) {
      static const OutputRule defaults;
      const OutputRule& lhs = before != nullptr ? *before : defaults;
      const OutputRule& rhs = after != nullptr ? *after : defaults;
      return lhs.enabled == rhs.enabled
          && lhs.mode == rhs.mode
          && lhs.position == rhs.position
          && lhs.scale == rhs.scale
          && lhs.transform == rhs.transform
          && lhs.vrr == rhs.vrr
          && lhs.hdr == rhs.hdr
          && lhs.sdrWhite == rhs.sdrWhite
          && lhs.mirror == rhs.mirror
          && lhs.sdrTransfer == rhs.sdrTransfer
          && lhs.bitDepth == rhs.bitDepth;
    }

    bool sameOutputLidClose(const OutputRule* before, const OutputRule* after) {
      static const OutputRule defaults;
      return (before != nullptr ? *before : defaults).lidClose == (after != nullptr ? *after : defaults).lidClose;
    }

    bool sameOutputColorProfile(const OutputRule* before, const OutputRule* after) {
      static const OutputRule defaults;
      return (before != nullptr ? *before : defaults).colorProfile == (after != nullptr ? *after : defaults).colorProfile;
    }

    bool sameOutputAutoRotate(const OutputRule* before, const OutputRule* after) {
      static const OutputRule defaults;
      const OutputRule& lhs = before != nullptr ? *before : defaults;
      const OutputRule& rhs = after != nullptr ? *after : defaults;
      return lhs.autoRotate == rhs.autoRotate && lhs.rotationLock == rhs.rotationLock;
    }

    bool sameOutputTearingPolicy(const OutputRule* before, const OutputRule* after) {
      static const OutputRule defaults;
      const OutputRule& lhs = before != nullptr ? *before : defaults;
      const OutputRule& rhs = after != nullptr ? *after : defaults;
      return lhs.allowTearing == rhs.allowTearing;
    }

    bool sameOutputScreenEffect(const OutputRule* before, const OutputRule* after) {
      static const OutputRule defaults;
      const OutputRule& lhs = before != nullptr ? *before : defaults;
      const OutputRule& rhs = after != nullptr ? *after : defaults;
      return lhs.screenEffect == rhs.screenEffect;
    }

    bool selectsScreenEffect(const Config& settings) {
      return std::ranges::any_of(settings.outputs, [](const OutputRule& rule) {
        return rule.screenEffect.has_value();
      });
    }

    bool sameAnimationEffects(const AnimationSettings& before, const AnimationSettings& after) {
      // Overview is the last event.
      for (unsigned slot = 0; slot <= static_cast<unsigned>(AnimationEvent::Overview); ++slot) {
        const auto event = static_cast<AnimationEvent>(slot);
        const std::string* lhs = before.eventEffect(event).effect;
        if (lhs != nullptr && *lhs != *after.eventEffect(event).effect) {
          return false;
        }
      }
      return before.windowsDrag == after.windowsDrag;
    }

    bool selectsEffect(const std::vector<WindowRule>& rules) {
      return std::ranges::any_of(rules, [](const WindowRule& rule) {
        return rule.borderEffect.has_value() || rule.windowEffect.has_value();
      });
    }

    bool decidesAttachment(const std::vector<WindowRule>& rules) {
      return std::ranges::any_of(rules, [](const WindowRule& rule) { return rule.attachToParent.has_value(); });
    }

    bool sameOutputDirectScanoutPolicy(const OutputRule* before, const OutputRule* after) {
      static const OutputRule defaults;
      const OutputRule& lhs = before != nullptr ? *before : defaults;
      const OutputRule& rhs = after != nullptr ? *after : defaults;
      return lhs.directScanout == rhs.directScanout && lhs.overlayPlanes == rhs.overlayPlanes;
    }

    bool sameOutputLayout(const OutputRule* before, const OutputRule* after) {
      static const OutputRule defaults;
      const OutputRule& lhs = before != nullptr ? *before : defaults;
      const OutputRule& rhs = after != nullptr ? *after : defaults;
      return lhs.layout == rhs.layout && lhs.workspaceAxis == rhs.workspaceAxis;
    }

    bool sameWindowTearingPolicy(const Config& before, const Config& after) {
      size_t beforeIndex = 0;
      size_t afterIndex = 0;
      while (true) {
        while (beforeIndex < before.windowRules.size() && !before.windowRules[beforeIndex].allowTearing.has_value()) {
          ++beforeIndex;
        }
        while (afterIndex < after.windowRules.size() && !after.windowRules[afterIndex].allowTearing.has_value()) {
          ++afterIndex;
        }
        const bool beforeEnd = beforeIndex == before.windowRules.size();
        const bool afterEnd = afterIndex == after.windowRules.size();
        if (beforeEnd || afterEnd) {
          return beforeEnd && afterEnd;
        }

        const WindowRule& lhs = before.windowRules[beforeIndex++];
        const WindowRule& rhs = after.windowRules[afterIndex++];
        if (lhs.appIdPatterns != rhs.appIdPatterns
            || lhs.titlePatterns != rhs.titlePatterns
            || lhs.xdgTagPatterns != rhs.xdgTagPatterns
            || lhs.matchContentType != rhs.matchContentType
            || lhs.matchFocused != rhs.matchFocused
            || lhs.matchFloating != rhs.matchFloating
            || lhs.matchMaximizedToEdges != rhs.matchMaximizedToEdges
            || lhs.matchPinned != rhs.matchPinned
            || lhs.matchScratchpad != rhs.matchScratchpad
            || lhs.matchAlone != rhs.matchAlone
            || lhs.matchLayouts != rhs.matchLayouts
            || lhs.matchOnlyWindow != rhs.matchOnlyWindow
            || lhs.matchDialog != rhs.matchDialog
            || lhs.matchCastTarget != rhs.matchCastTarget
            || lhs.matchAtStartup != rhs.matchAtStartup
            || lhs.allowTearing != rhs.allowTearing) {
          return false;
        }
      }
    }

    bool sameWorkspaceInventory(const OutputRule* before, const OutputRule* after) {
      static const OutputRule defaults;
      const OutputRule& lhs = before != nullptr ? *before : defaults;
      const OutputRule& rhs = after != nullptr ? *after : defaults;
      return lhs.workspaces == rhs.workspaces && lhs.minWorkspaces == rhs.minWorkspaces;
    }

    bool sameDynamicWorkspaceDeclarations(const Config& before, const Config& after) {
      size_t beforeIndex = 0;
      size_t afterIndex = 0;
      while (true) {
        while (beforeIndex < before.workspaceRules.size() && before.workspaceRules[beforeIndex].index) {
          ++beforeIndex;
        }
        while (afterIndex < after.workspaceRules.size() && after.workspaceRules[afterIndex].index) {
          ++afterIndex;
        }
        const bool beforeEnd = beforeIndex == before.workspaceRules.size();
        const bool afterEnd = afterIndex == after.workspaceRules.size();
        if (beforeEnd || afterEnd) {
          return beforeEnd && afterEnd;
        }

        const WorkspaceConfig& lhs = before.workspaceRules[beforeIndex++];
        const WorkspaceConfig& rhs = after.workspaceRules[afterIndex++];
        if (lhs.name != rhs.name || !outputNamesEqual(lhs.output, rhs.output)) {
          return false;
        }
      }
    }

    // Equal but for the fields a theme sets: scheme, pure black, accent, glass, blur recipe, shadow shape, corners, edges. Every
    // other field (ui scale, language, title and tab bars, blur on or off) changes what an open overview laid out.
    bool sameAppearanceLayout(const AppearanceSettings& before, const AppearanceSettings& after) {
      AppearanceSettings look = before;
      look.scheme = after.scheme;
      look.accent = after.accent;
      look.glassTint = after.glassTint;
      look.glassBlur = after.glassBlur;
      look.glassLens = after.glassLens;
      look.edgeReflection = after.edgeReflection;
      look.edgeReflectionStrength = after.edgeReflectionStrength;
      look.windowGlassTint = after.windowGlassTint;
      look.windowGlassBlur = after.windowGlassBlur;
      look.reduceTransparency = after.reduceTransparency;
      look.increaseContrast = after.increaseContrast;
      look.pureBlack = after.pureBlack;
      look.windowEdge = after.windowEdge;
      look.cornerRadius = after.cornerRadius;
      look.cornerScale = after.cornerScale;
      look.blur.passes = after.blur.passes;
      look.blur.radius = after.blur.radius;
      look.blur.saturation = after.blur.saturation;
      look.shadow.softness = after.shadow.softness;
      look.shadow.offsetX = after.shadow.offsetX;
      look.shadow.offsetY = after.shadow.offsetY;
      return look == after;
    }

  } // namespace

  std::vector<std::string> configuredEffectActionRoots(const Config& config) {
    std::vector<std::string> roots;
    const auto add = [&roots](const Keybind& bind) {
      if (const auto reference = effectActionReference(bind)) {
        roots.emplace_back(reference->name);
      }
    };
    for (const auto& bind : config.keybinds) {
      add(bind);
    }
    for (const auto& corner : config.hotCorners.corners) {
      if (corner.enabled && corner.action) {
        add(*corner.action);
      }
    }
    for (const GestureSettings* gesture :
         {&config.gestures.threeHorizontal, &config.gestures.threeVertical, &config.gestures.fourHorizontal,
          &config.gestures.fourVertical, &config.gestures.fourPinch}) {
      if (gesture->use != GestureUse::Actions) {
        continue;
      }
      for (const auto& action : gesture->actions) {
        if (action) {
          add(*action);
        }
      }
    }
    std::ranges::sort(roots);
    roots.erase(std::ranges::unique(roots).begin(), roots.end());
    return roots;
  }

  ConfigEffects ConfigEffects::between(const Config& before, const Config& after) {
    // A new descriptor rule can override an existing connector rule for a live
    // output. Without runtime identities here, a name-set change must
    // conservatively refresh every output projection.
    const bool outputNamesChanged = outputRuleNamesChanged(before, after);
    const bool outputState = outputNamesChanged || outputProjectionChanged(before, after, sameOutputState);
    const bool tearingPolicy = outputNamesChanged
        || outputProjectionChanged(before, after, sameOutputTearingPolicy)
        || !sameWindowTearingPolicy(before, after);
    const bool directScanoutPolicy =
        outputNamesChanged || outputProjectionChanged(before, after, sameOutputDirectScanoutPolicy);
    const bool workspaceInventory = outputNamesChanged
        || outputProjectionChanged(before, after, sameWorkspaceInventory)
        || before.workspaces.emptyAbove != after.workspaces.emptyAbove
        || !sameDynamicWorkspaceDeclarations(before, after);
    const bool outputLayout = outputNamesChanged || outputProjectionChanged(before, after, sameOutputLayout);
    const bool sceneBlur =
        before.appearance.blur != after.appearance.blur || before.optimizedBlurNeeded() != after.optimizedBlurNeeded();
    // What role glass looks like (configRoleSettings) and the ink of the roles that follow the scheme.
    const auto roleGlass = [](const AppearanceSettings& a) {
      return std::tie(a.scheme, a.glassTint, a.glassBlur, a.glassLens, a.edgeReflection, a.edgeReflectionStrength, a.reduceTransparency,
                      a.increaseContrast);
    };
    const bool focusDim = before.animation.enabled != after.animation.enabled
        || before.animation.dimUnfocused != after.animation.dimUnfocused;
    const bool effectsChanged = before.effects != after.effects
        || configuredEffectActionRoots(before) != configuredEffectActionRoots(after)
        || (outputNamesChanged && (selectsScreenEffect(before) || selectsScreenEffect(after)))
        || outputProjectionChanged(before, after, sameOutputScreenEffect)
        || !sameAnimationEffects(before.animation, after.animation)
        || (before.windowRules != after.windowRules
            && (selectsEffect(before.windowRules) || selectsEffect(after.windowRules)));
    const bool viewChrome =
        before.appearance != after.appearance || before.colors != after.colors || before.windowRules != after.windowRules
        || focusDim;
    // A theme moves only colours and appearance looks: cards and chrome re-read them in layout, so the overview stays.
    const bool lookOnly =
        sameAppearanceLayout(before.appearance, after.appearance) && before.windowRules == after.windowRules && !focusDim;
    const Overview overview = before.overview != after.overview || (viewChrome && !lookOnly) ? Overview::Close
        : viewChrome                                                                         ? Overview::Look
                                                                                             : Overview::None;
    // The magnifier's keys write its settings while held, so they must not reconfigure the keyboard.
    InputSettings inputButZoom = after.input;
    inputButZoom.accessibility.zoom = before.input.accessibility.zoom;
    return {
        .outputState = outputState,
        .lidHold = outputNamesChanged || outputProjectionChanged(before, after, sameOutputLidClose),
        .colorProfile = outputNamesChanged || outputProjectionChanged(before, after, sameOutputColorProfile),
        .autoRotate = outputNamesChanged || outputProjectionChanged(before, after, sameOutputAutoRotate),
        .tearingPolicy = tearingPolicy,
        .directScanoutPolicy = directScanoutPolicy,
        .workspaceInventory = workspaceInventory,
        .workspaceLayout = workspaceInventory
            || outputLayout
            || before.layout != after.layout
            || before.workspaceRules != after.workspaceRules
            || before.appearance.totalBorderWidth() != after.appearance.totalBorderWidth()
            // Title and tab bars take their height, scaled, out of a tile.
            || before.appearance.uiScale != after.appearance.uiScale
            || before.appearance.tabBar != after.appearance.tabBar
            || before.appearance.titleBar != after.appearance.titleBar,
        .sceneBlur = sceneBlur,
        // [colors] owns the border, backdrop, insert-hint, and shadow colors, so
        // any color edit refreshes window chrome.
        .viewChrome = viewChrome,
        .layerEffects = sceneBlur || roleGlass(before.appearance) != roleGlass(after.appearance)
            || before.layerRules != after.layerRules,
        .animation = before.animation != after.animation,
        .input = before.input != inputButZoom || before.hotCorners != after.hotCorners || before.gestures != after.gestures,
        .zoom = before.input.accessibility.zoom != after.input.accessibility.zoom,
        .overview = overview,
        .effects = effectsChanged,
        .dialogAttachment = before.general.attachModalDialogs != after.general.attachModalDialogs
            || (before.windowRules != after.windowRules
                && (decidesAttachment(before.windowRules) || decidesAttachment(after.windowRules))),
        .screenCorners = before.screenCorners != after.screenCorners,
    };
  }

  ConfigEffects ConfigEffects::everything() {
    return {
        .outputState = true,
        .lidHold = true,
        .colorProfile = true,
        .autoRotate = true,
        .tearingPolicy = true,
        .directScanoutPolicy = true,
        .workspaceInventory = true,
        .workspaceLayout = true,
        .sceneBlur = true,
        .viewChrome = true,
        .layerEffects = true,
        .animation = true,
        .input = true,
        .zoom = true,
        .overview = Overview::Close,
        .effects = true,
        .dialogAttachment = true,
        .screenCorners = true,
    };
  }

  ConfigChange ConfigChange::everything() {
    return {
        .colors = true,
        .appearance = true,
        .animation = true,
        .overview = true,
        .hotCorners = true,
        .gestures = true,
        .screenCorners = true,
        .layout = true,
        .workspaces = true,
        .general = true,
        .drm = true,
        .environment = true,
        .events = true,
        .input = true,
        .keybinds = true,
        .globalShortcuts = true,
        .outputs = true,
        .windowRules = true,
        .layerRules = true,
        .securityContextRules = true,
        .scratchpads = true,
        .workspaceRules = true,
        .effects = true,
    };
  }

  ConfigChange ConfigChange::between(const Config& before, const Config& after) {
    return {
        .colors = before.colors != after.colors,
        .appearance = before.appearance != after.appearance,
        .animation = before.animation != after.animation,
        .overview = before.overview != after.overview,
        .hotCorners = before.hotCorners != after.hotCorners,
        .gestures = before.gestures != after.gestures,
        .screenCorners = before.screenCorners != after.screenCorners,
        .layout = before.layout != after.layout,
        .workspaces = before.workspaces != after.workspaces,
        .general = before.general != after.general,
        .drm = before.drm != after.drm,
        .environment = before.environment != after.environment,
        .events = before.events != after.events,
        .input = before.input != after.input,
        .keybinds = before.keybinds != after.keybinds,
        .globalShortcuts = before.globalShortcuts != after.globalShortcuts,
        .outputs = before.outputs != after.outputs,
        .windowRules = before.windowRules != after.windowRules,
        .layerRules = before.layerRules != after.layerRules,
        .securityContextRules = before.securityContextRules != after.securityContextRules,
        .scratchpads = before.scratchpads != after.scratchpads,
        .workspaceRules = before.workspaceRules != after.workspaceRules,
        .effects = before.effects != after.effects,
    };
  }

  std::string ConfigChange::summary() const {
    std::string out;
    const auto add = [&out](bool changed, std::string_view name) {
      if (!changed) {
        return;
      }
      if (!out.empty()) {
        out += ", ";
      }
      out += name;
    };
    add(colors, "colors");
    add(appearance, "appearance");
    add(animation, "animation");
    add(overview, "overview");
    add(hotCorners, "hot corners");
    add(gestures, "gestures");
    add(screenCorners, "screen corners");
    add(layout, "layout");
    add(workspaces, "workspaces");
    add(general, "general");
    add(drm, "drm");
    add(environment, "environment");
    add(events, "events");
    add(input, "input");
    add(keybinds, "keybinds");
    add(globalShortcuts, "global shortcuts");
    add(outputs, "outputs");
    add(windowRules, "window rules");
    add(layerRules, "layer rules");
    add(securityContextRules, "security context rules");
    add(scratchpads, "scratchpads");
    add(workspaceRules, "workspace rules");
    add(effects, "effects");
    return out;
  }

  std::string ConfigEffects::summary() const {
    std::string out;
    const auto add = [&out](bool changed, std::string_view name) {
      if (!changed) {
        return;
      }
      if (!out.empty()) {
        out += ", ";
      }
      out += name;
    };
    add(outputState, "output state");
    add(lidHold, "lid hold");
    add(colorProfile, "color profile");
    add(autoRotate, "auto rotation");
    add(tearingPolicy, "tearing policy");
    add(directScanoutPolicy, "direct scanout policy");
    add(workspaceInventory, "workspace inventory");
    add(workspaceLayout, "workspace layout");
    add(sceneBlur, "scene blur");
    add(viewChrome, "view chrome");
    add(animation, "animation state");
    add(layerEffects, "layer effects");
    add(input, "input");
    add(zoom, "zoom");
    add(overview == Overview::Look, "overview look");
    add(overview == Overview::Close, "overview close");
    add(effects, "effects");
    add(dialogAttachment, "dialog attachment");
    add(screenCorners, "screen corners");
    return out;
  }
} // namespace andromeda
