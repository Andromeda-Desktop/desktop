#include "config/config.h"
#include "config/frame_limits.h"
#include "config/resolve.h"
#include "config/store.h"
#include "core/animation_loop.h"
#include "core/log.h"
#include "core/render_device.h"
#include "layer/layer_surface.h"
#include "layout/scrolling.h"
#include "model/activity_port.h"
#include "model/focus_port.h"
#include "model/model_context.h"
#include "model/model_events.h"
#include "model/output_policy_port.h"
#include "model/overview_port.h"
#include "output/output.h"
#include "scene/effect_registry.h"
#include "scene/effect_slots.h"
#include "scene/surface_blur.h"
#include "server/server.h"
#include "view/game_identity.h"
#include "view/size_hints.h"
#include "view/view.h"
#include "view/view_internal.h"
#include "view/windows.h"
// clang-format off
#include "wlr.h"
// clang-format on
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"

namespace andromeda {
  namespace {
    constexpr Logger kLog("view");

    template <typename T>
    bool unseenInitialRuleValue(
        const std::optional<T>& current, const std::vector<ResolvedWindowRule>& history,
        const std::optional<T> ResolvedWindowRule::* member
    ) {
      return current.has_value() && std::ranges::none_of(history, [&](const ResolvedWindowRule& previous) {
               return previous.*member == current;
             });
    }

    bool unseenInitialExtentValue(
        const std::optional<int>& currentPixels, const std::optional<double>& currentFraction,
        const std::vector<ResolvedWindowRule>& history, const std::optional<int> ResolvedWindowRule::* pixelsMember,
        const std::optional<double> ResolvedWindowRule::* fractionMember
    ) {
      if (currentPixels) {
        return std::ranges::none_of(history, [&](const ResolvedWindowRule& previous) {
          return previous.*pixelsMember == currentPixels;
        });
      }
      return currentFraction.has_value() && std::ranges::none_of(history, [&](const ResolvedWindowRule& previous) {
               return !(previous.*pixelsMember).has_value() && previous.*fractionMember == currentFraction;
             });
    }
  } // namespace

  using view_detail::windowRuleWorkspace;
  using view_detail::windowRuleWorkspaceGroup;

  // True when this window is in the workspace's only tiled column.
  bool View::isAloneInLayout() const { return tiled() && m_workspace != nullptr && m_workspace->isAloneInLayout(this); }

  // True when nothing else occupies the workspace, a float counting as much as a tile.
  bool View::isOnlyWindowOnWorkspace() const { return m_workspace != nullptr && m_workspace->isOnlyVisibleView(this); }

  // Reads the rules with the alone state forced either way, so the alone effect knows what it should change, and so
  // the opening configure can read the alone rules while the view is not in the layout yet.
  ResolvedWindowRule View::resolveRulesWithAlone(bool alone) const {
    WindowRuleState state = ruleState();
    state.alone = alone;
    return resolveWindowRules(
        config(), ruleText(appId()), ruleText(title()), m_xdgTag, m_contentType, state, m_model.animation.uptimeMs()
    );
  }

  // The difference between the alone and not-alone rules. Only the five size-related fields are kept: the others
  // are handled by the normal dynamic rules.
  ResolvedWindowRule View::aloneRuleDiff(const ResolvedWindowRule& alone, const ResolvedWindowRule& other) const {
    ResolvedWindowRule diff;
    if (alone.defaultFullscreen != other.defaultFullscreen) {
      diff.defaultFullscreen = alone.defaultFullscreen;
    }
    if (alone.defaultMaximizeToEdges != other.defaultMaximizeToEdges) {
      diff.defaultMaximizeToEdges = alone.defaultMaximizeToEdges;
    }
    if (alone.defaultMaximize != other.defaultMaximize) {
      diff.defaultMaximize = alone.defaultMaximize;
    }
    if (alone.defaultScrollingExtentPx != other.defaultScrollingExtentPx) {
      diff.defaultScrollingExtentPx = alone.defaultScrollingExtentPx;
    }
    if (alone.defaultScrollingExtent != other.defaultScrollingExtent) {
      diff.defaultScrollingExtent = alone.defaultScrollingExtent;
    }
    return diff;
  }

  // Applies one effect at a time, in the same order as at map time. Returns whether the effect was applied: if the
  // window is already there, or the layout cannot do it, nothing is claimed and leaving alone will not undo anything.
  // The exception is a state the opening configure seeded from these same rules, which this pass takes over.
  bool View::applyAloneRuleEffects(const ResolvedWindowRule& delta) {
    if (delta.defaultFullscreen && *delta.defaultFullscreen) {
      if (scheduledFullscreen() && m_aloneOpeningSeed != AloneSeed::Fullscreen) {
        return false;
      }
      setFullscreen(true);
      m_aloneAction = AloneAction::Fullscreen;
      return true;
    }
    if (delta.defaultMaximizeToEdges && *delta.defaultMaximizeToEdges) {
      if ((maximizedToEdges() && m_aloneOpeningSeed != AloneSeed::MaximizeToEdges) || scheduledFullscreen()) {
        return false;
      }
      setMaximizedToEdges(true);
      m_aloneAction = AloneAction::MaximizeToEdges;
      return true;
    }
    if (!openingParented() && delta.defaultMaximize && *delta.defaultMaximize) {
      if (scheduledMaximized() && m_aloneOpeningSeed != AloneSeed::Maximize) {
        return false;
      }
      setMaximized(true);
      m_aloneAction = AloneAction::Maximize;
      return true;
    }
    if ((delta.defaultScrollingExtentPx || delta.defaultScrollingExtent)
        && m_workspace != nullptr
        && !scheduledFullscreen()
        && !maximizedToEdges()
        && !scheduledMaximized()) {
      ScrollingLayout* scrolling = m_workspace->scrollingLayout();
      if (scrolling != nullptr) {
        const int column = scrolling->columnOf(this);
        if (column >= 0) {
          // Pixel rules take precedence over fraction rules
          if (delta.defaultScrollingExtentPx) {
            const int target = *delta.defaultScrollingExtentPx;
            const double current = scrolling->widthFraction(column);
            if (target != current) {
              m_aloneSavedWidthFrac = current;
              scrolling->setWidthFromPixels(column, m_workspace->scrollViewportExtent(), target);
              m_workspace->markArrange();
              m_aloneAction = AloneAction::Width;
              return true;
            }
          } else if (delta.defaultScrollingExtent) {
            const double target = *delta.defaultScrollingExtent;
            const double current = scrolling->widthFraction(column);
            if (target != current) {
              m_aloneSavedWidthFrac = current;
              scrolling->setWidthFraction(column, target);
              m_workspace->markArrange();
              m_aloneAction = AloneAction::Width;
              return true;
            }
          }
          m_aloneSavedWidthFrac = scrolling->widthFraction(-1);
          m_aloneAction = AloneAction::Width;
          return true;
        }
      }
    }
    return false;
  }

  // Undoes the effect that was applied. For the width, the value saved before is restored, it is cleared even when
  // the window no longer has a column (the layout changed).
  void View::revertAloneRuleEffects() {
    switch (m_aloneAction) {
    case AloneAction::Fullscreen:
      if (scheduledFullscreen()) {
        setFullscreen(false);
      }
      break;
    case AloneAction::MaximizeToEdges:
      if (maximizedToEdges()) {
        setMaximizedToEdges(false);
      }
      break;
    case AloneAction::Maximize:
      if (scheduledMaximized() && !maximizedToEdges()) {
        setMaximized(false);
      }
      break;
    case AloneAction::Width:
      if (m_workspace != nullptr) {
        ScrollingLayout* scrolling = m_workspace->scrollingLayout();
        if (scrolling != nullptr) {
          const int column = scrolling->columnOf(this);
          if (column >= 0) {
            const std::optional<double> notAloneWidth = resolveRulesWithAlone(false).defaultScrollingExtent;
            const double restore = notAloneWidth.value_or(m_aloneSavedWidthFrac.value_or(scrolling->widthFraction(-1)));
            scrolling->setWidthFraction(column, restore);
            m_workspace->markArrange();
          }
        }
        m_aloneSavedWidthFrac.reset();
      }
      break;
    case AloneAction::None:
      break;
    }
    m_aloneAction = AloneAction::None;
  }

  void View::releaseColumnWideAloneEffect() {
    if (!m_aloneEffectsActive || m_workspace == nullptr) {
      return;
    }
    if (m_aloneAction != AloneAction::Maximize && m_aloneAction != AloneAction::Width) {
      return;
    }
    const int column = m_workspace->layout().columnOf(this);
    if (column < 0) {
      return;
    }
    const auto& views = m_workspace->layout().columns()[static_cast<size_t>(column)].views;
    if (views.size() <= 1) {
      return;
    }
    // toggleFloating unmaximizes, then re-maximizes the float; keep it owned for the alone pass.
    const bool maximizeAlreadyUndone =
        m_aloneAction == AloneAction::Maximize && (!scheduledMaximized() || maximizedToEdges());
    if (!maximizeAlreadyUndone) {
      revertAloneRuleEffects();
      m_aloneEffectsActive = false;
      m_lastAloneDelta = {};
    }
    // The column survives, so its peers can reapply their own effects.
    for (View* other : views) {
      if (other != this) {
        other->m_lastAloneDelta = {};
      }
    }
  }

  // Called by the workspace whenever the tiled columns change, or on a config reload. The dynamic rules come first, so
  // `match.is_only_window` lands with them. If the window leaves the only column, the applied effect is undone. While
  // alone, the settings are only re-applied when the effective ones changed; gaining or losing a peer in the column
  // changes them too, because fullscreen and maximize-to-edges stop being applicable.
  bool View::notifyAloneStateChanged() {
    if (!mapped() || m_workspace == nullptr) {
      return false;
    }
    refreshStateRuleEffects();
    const bool alone = isAloneInLayout();
    const bool soleTiled = m_workspace->isOnlyTiledView(this);
    if (!alone) {
      if (!m_aloneEffectsActive) {
        // The window may become alone again with the same rules, so the old answer must not suppress that pass.
        m_lastAloneDelta = ResolvedWindowRule{};
        return false;
      }
      revertAloneRuleEffects();
      m_lastAloneDelta = ResolvedWindowRule{};
      m_aloneEffectsActive = false;
      m_workspace->ensureFocusedVisible();
      return true;
    }
    ResolvedWindowRule delta = aloneRuleDiff(resolvedRules(), resolveRulesWithAlone(false));
    // A column can hold several windows. Fullscreen and maximize-to-edges cover the output, so they still need the
    // window to be the only tile; maximize and the scrolling extent belong to the whole column and stay applicable.
    if (!soleTiled) {
      delta.defaultFullscreen.reset();
      delta.defaultMaximizeToEdges.reset();
    }
    if (delta == m_lastAloneDelta) {
      return false;
    }
    bool changed = false;
    if (m_aloneEffectsActive) {
      revertAloneRuleEffects();
      changed = true;
    }
    const bool applied = applyAloneRuleEffects(delta);
    m_lastAloneDelta = std::move(delta);
    m_aloneEffectsActive = applied;
    return changed || applied;
  }

  // The alone rules can name the column the window opens in, and the attach must know that name before it looks for
  // the column, so a peer opening through the same name finds this window.
  void View::registerOpeningAloneColumn() {
    if (m_workspace == nullptr || !tiled() || m_workspace->layoutMode() == LayoutMode::Floating) {
      return;
    }
    const ResolvedWindowRule alone = resolveRulesWithAlone(true);
    if (m_workspace->wouldBeAloneInLayout(
            this, alone.defaultScrollingColumn.value_or(""), alone.defaultScrollingColumnOrder
        )) {
      m_namedScrollingColumnName = alone.defaultScrollingColumn;
      m_namedScrollingColumnOrder = alone.defaultScrollingColumnOrder;
    }
  }

  // The opening configure states a window that will be in the only tiled column from its alone rules, before the view
  // is in the layout. Now that it is, notifyAloneStateChanged hands that state to the alone effect, so leaving alone
  // undoes it again. The seed is single-use: a later pass must not take over a state the user or the client chose.
  void View::settleOpeningAloneState() {
    // Restored maximize only steals alone ownership when the compositor honors it. Otherwise the alone rule owns the
    // state like any other window, and the client's session flag is ignored.
    const bool maximizedSeed =
        m_aloneOpeningSeed == AloneSeed::MaximizeToEdges || m_aloneOpeningSeed == AloneSeed::Maximize;
    const bool clientRequested = m_aloneOpeningSeed == AloneSeed::Fullscreen
        ? requestedFullscreen()
        : maximizedSeed && requestedMaximized() && honorsRestoredMaximize();
    const bool soleTiled = m_workspace != nullptr && m_workspace->isOnlyTiledView(this);
    if (clientRequested) {
      // The client has asked for the state itself since the opening configure, so it owns it.
      m_aloneOpeningSeed = AloneSeed::None;
    } else if (!isAloneInLayout()) {
      // Another column reached the workspace first, so nothing owns the seeded state: neither the client nor the
      // window's not-alone rules. The arrange the attach marked carries the tiled size.
      if (m_aloneOpeningSeed == AloneSeed::Fullscreen) {
        setFullscreen(false, FullscreenExitLayout::DeferToCaller);
      } else if (m_aloneOpeningSeed == AloneSeed::MaximizeToEdges) {
        setMaximizedToEdges(false);
      } else if (m_aloneOpeningSeed == AloneSeed::Maximize) {
        setMaximized(false);
      }
    } else if (!soleTiled) {
      // Another window joined the column. The output-covering states no longer apply, while a maximized column and
      // its extent do.
      if (m_aloneOpeningSeed == AloneSeed::Fullscreen) {
        setFullscreen(false, FullscreenExitLayout::DeferToCaller);
      } else if (m_aloneOpeningSeed == AloneSeed::MaximizeToEdges) {
        setMaximizedToEdges(false);
      }
    }
    notifyAloneStateChanged();
    m_aloneOpeningSeed = AloneSeed::None;
  }

  double View::frameLimit() {
    const double limit = m_frameLimit.value_or(resolvedRules().frameLimit.value_or(0.0));
    return limit > 0.0 ? std::max(limit, kLeastFrameLimit) : 0.0;
  }

  bool View::frameLimitRuled() { return resolvedRules().frameLimit.has_value(); }

  bool View::confinePointer() { return resolvedRules().confinePointer.value_or(false); }

  std::optional<double> View::touchpadScrollFactor() { return resolvedRules().touchpadScrollFactor; }

  bool View::allowsShortcutsInhibit() { return resolvedRules().allowShortcutsInhibit.value_or(true); }

  std::optional<bool> View::tearingRuleOverride() { return resolvedRules().allowTearing; }

  bool View::game() {
    const std::string id = appId() != nullptr ? appId() : "";
    if (m_gameAppId != id) {
      m_gameAppId = id;
      m_launchedAsGame = processLaunchedAsGame(pid());
      m_desktopEntryGame = desktopEntryIsGame(id);
    }
    return isGame({
        .rule = resolvedRules().game,
        .contentTypeGame = m_contentType == ContentType::Game,
        .appId = id,
        .launchedAsGame = m_launchedAsGame,
        .desktopEntryGame = m_desktopEntryGame,
    });
  }

  void View::applyWindowRules() {
    if (!mapped()) {
      return;
    }
    // Late app ID or title settlement may select opening rules, but identity hints changed after map must not select
    // new one-shot behavior. is_alone never selects opening settings: alone effects are applied and undone on every
    // change to the workspace's tiled set.
    const ResolvedWindowRule rule = resolveWindowRules(
        config(), m_initialRulesAppId, m_initialRulesTitle, m_initialRulesXdgTag, m_initialRulesContentType,
        m_initialRuleState, m_model.animation.uptimeMs()
    );
    // An attached dialog's placement is its parent's, so the placement rules have nothing to act on.
    if (attached()) {
      m_initialRules = rule;
      m_initialRuleHistory.push_back(rule);
      applyDynamicRules();
      return;
    }
    ScratchpadManager* scratchpadManager = m_model.windows.scratchpads();
    const bool wasInScratchpad = scratchpadManager != nullptr && scratchpadManager->contains(this);
    const bool scratchpadChanged =
        unseenInitialRuleValue(rule.defaultScratchpad, m_initialRuleHistory, &ResolvedWindowRule::defaultScratchpad);
    const bool defaultFloatingChanged =
        unseenInitialRuleValue(rule.defaultFloating, m_initialRuleHistory, &ResolvedWindowRule::defaultFloating);
    const bool floatingWidthChanged = unseenInitialExtentValue(
        rule.defaultFloatingWidthPx, rule.defaultFloatingWidth, m_initialRuleHistory,
        &ResolvedWindowRule::defaultFloatingWidthPx, &ResolvedWindowRule::defaultFloatingWidth
    );
    const bool floatingHeightChanged = unseenInitialExtentValue(
        rule.defaultFloatingHeightPx, rule.defaultFloatingHeight, m_initialRuleHistory,
        &ResolvedWindowRule::defaultFloatingHeightPx, &ResolvedWindowRule::defaultFloatingHeight
    );
    const bool floatingPositionChanged =
        unseenInitialRuleValue(rule.defaultPosition, m_initialRuleHistory, &ResolvedWindowRule::defaultPosition);
    bool floatingGeometryAppliedOnTransition = false;
    const bool enteringFloatingByRule = !wasInScratchpad && defaultFloatingChanged && *rule.defaultFloating && tiled();
    const bool placementChanged =
        (rule.defaultOutput.has_value() || rule.defaultWorkspace.has_value())
        && std::ranges::none_of(m_initialRuleHistory, [&](const ResolvedWindowRule& previous) {
             return previous.defaultOutput == rule.defaultOutput && previous.defaultWorkspace == rule.defaultWorkspace;
           });

    const bool namedScrollingColumnTupleUnseen =
        rule.defaultScrollingColumn.has_value()
        && std::ranges::none_of(m_initialRuleHistory, [&](const ResolvedWindowRule& previous) {
             return previous.defaultScrollingColumn == rule.defaultScrollingColumn
                 && previous.defaultScrollingColumnOrder == rule.defaultScrollingColumnOrder;
           });
    const bool namedScrollingColumnNameChanged =
        namedScrollingColumnTupleUnseen && rule.defaultScrollingColumn != m_namedScrollingColumnName;
    const bool namedScrollingColumnOrderChanged =
        namedScrollingColumnTupleUnseen && rule.defaultScrollingColumn == m_namedScrollingColumnName;
    std::optional<Workspace::NamedScrollingColumnChange> namedScrollingColumnChange;
    if (namedScrollingColumnNameChanged) {
      namedScrollingColumnChange = Workspace::NamedScrollingColumnChange::Name;
    } else if (namedScrollingColumnOrderChanged) {
      namedScrollingColumnChange = Workspace::NamedScrollingColumnChange::Order;
    }
    if (namedScrollingColumnChange) {
      m_namedScrollingColumnName = rule.defaultScrollingColumn;
      m_namedScrollingColumnOrder = rule.defaultScrollingColumnOrder;
    }

    if (!wasInScratchpad && placementChanged && m_workspace != nullptr) {
      const bool wasActivated = m_activated;
      WorkspaceGroup* targetGroup = windowRuleWorkspaceGroup(m_model.screens, rule, m_workspace->group());
      Workspace* target = windowRuleWorkspace(targetGroup, rule);
      if (target != nullptr && target != m_workspace) {
        setWorkspace(target, false);
        if (m_workspace == target) {
          if (!enteringFloatingByRule) {
            target->layoutAttach(
                this, rule.defaultScrollingExtent, rule.defaultScrollingExtentPx, LayoutAttachOrigin::OpeningView
            );
            if (tiled() && scheduledMaximized() && !maximizedToEdges()) {
              setMaximized(true);
            }
          }
          if (wasActivated) {
            m_model.ports.focus->focusView(this, FocusReason::Startup);
          }
        }
      }
    }

    // Identity can arrive after map. Apply a newly selected one-shot value, but never replay a value already applied at
    // map over the user's later state.
    // Move first so a simultaneous floating-size rule resolves against the destination output.
    if (!wasInScratchpad && defaultFloatingChanged) {
      const bool wantFloat = *rule.defaultFloating;
      if (wantFloat) {
        transitionPlacement({.event = PlacementEvent::ClearLayoutFloat});
      }
      if (wantFloat != !tiled()) {
        if (wantFloat) {
          if (floatingWidthChanged) {
            m_pendingFloatingWidthPx = rule.defaultFloatingWidthPx;
            m_pendingFloatingWidth = rule.defaultFloatingWidth;
          }
          if (floatingHeightChanged) {
            m_pendingFloatingHeightPx = rule.defaultFloatingHeightPx;
            m_pendingFloatingHeight = rule.defaultFloatingHeight;
          }
          if (floatingPositionChanged) {
            m_pendingFloatingPosition = rule.defaultPosition;
          }
        }
        setFloating(wantFloat);
        floatingGeometryAppliedOnTransition = wantFloat && !tiled();
      }
    }

    if (namedScrollingColumnChange && m_workspace != nullptr) {
      m_workspace->applyNamedScrollingColumnRule(
          this, rule.defaultScrollingExtent, rule.defaultScrollingExtentPx, *namedScrollingColumnChange
      );
    }

    std::optional<std::string_view> scratchpadTarget;
    if ((!wasInScratchpad || scratchpadChanged)
        && rule.defaultScratchpad
        && scratchpadManager != nullptr
        && scratchpadManager->hasScratchpad(*rule.defaultScratchpad)) {
      scratchpadTarget = *rule.defaultScratchpad;
    } else if (wasInScratchpad) {
      scratchpadTarget = scratchpadManager->nameFor(this);
    }
    const bool updateScratchpad =
        scratchpadTarget && (scratchpadChanged || (wasInScratchpad && (placementChanged || defaultFloatingChanged)));

    bool assignedScratchpad = false;
    if (updateScratchpad) {
      Output* savedOutput = wasInScratchpad ? scratchpadManager->restoreOutputFor(this) : nullptr;
      Workspace* targetWorkspace = !wasInScratchpad ? m_workspace : nullptr;
      Output* targetOutput = targetWorkspace != nullptr && targetWorkspace->group() != nullptr
          ? targetWorkspace->group()->output()
          : savedOutput;
      if (placementChanged) {
        WorkspaceGroup* fallbackGroup = targetOutput != nullptr ? targetOutput->workspaceGroup() : nullptr;
        WorkspaceGroup* targetGroup = windowRuleWorkspaceGroup(m_model.screens, rule, fallbackGroup);
        targetWorkspace = windowRuleWorkspace(targetGroup, rule);
        targetOutput = targetGroup != nullptr ? targetGroup->output() : targetOutput;
      }
      if (targetOutput == nullptr) {
        targetOutput = currentOutput();
      }
      std::optional<bool> restoreTiled;
      if (!wasInScratchpad) {
        restoreTiled = placedPinned() ? restoresTiledOnUnpin() : tiled();
      }
      if (defaultFloatingChanged) {
        restoreTiled = !*rule.defaultFloating;
      }
      if (targetOutput != nullptr) {
        const bool wasActivated = m_activated;
        assignedScratchpad = scratchpadManager->assignAutomatic(
            this, *scratchpadTarget, targetOutput,
            ScratchpadManager::AutomaticAdmission{
                .restoreOutput = targetOutput,
                .restoreWorkspace = targetWorkspace,
                .focusOrigin = currentOutput(),
                .restoreTiled = restoreTiled,
                .updateRestoreLocation = !wasInScratchpad || placementChanged,
            }
        );
        if (assignedScratchpad
            && scratchpadChanged
            && rule.defaultFocused.value_or(false)
            && scratchpadManager->summon(*scratchpadTarget, targetOutput, this)
            && wasActivated) {
          m_model.ports.focus->focusView(this, FocusReason::Startup);
        }
      }
    }
    const bool inScratchpad = wasInScratchpad || assignedScratchpad;
    if (!inScratchpad
        && unseenInitialRuleValue(rule.defaultPinned, m_initialRuleHistory, &ResolvedWindowRule::defaultPinned)) {
      setPinned(*rule.defaultPinned, false);
    }

    ScrollingLayout* scrolling = m_workspace != nullptr ? m_workspace->scrollingLayout() : nullptr;
    const bool defaultExtentChanged = unseenInitialExtentValue(
        rule.defaultScrollingExtentPx, rule.defaultScrollingExtent, m_initialRuleHistory,
        &ResolvedWindowRule::defaultScrollingExtentPx, &ResolvedWindowRule::defaultScrollingExtent
    );
    const bool ownsNamedScrollingColumnExtent =
        m_displacedHome ? m_displacedHome->ownsNamedScrollingColumnExtent : m_ownsNamedScrollingColumnExtent;
    if (defaultExtentChanged
        && tiled()
        && m_namedScrollingColumnName
        && m_displacedHome
        && ownsNamedScrollingColumnExtent) {
      m_displacedHome->pendingNamedScrollingColumnExtentPx = rule.defaultScrollingExtentPx;
      m_displacedHome->pendingNamedScrollingColumnExtent = rule.defaultScrollingExtent;
    }
    const bool canResizeCurrentNamedScrollingColumn =
        ownsNamedScrollingColumnExtent && (!m_displacedHome || m_ownsNamedScrollingColumnExtent);
    if (defaultExtentChanged
        && tiled()
        && scrolling != nullptr
        && (!m_namedScrollingColumnName || canResizeCurrentNamedScrollingColumn)) {
      const int column = scrolling->columnOf(this);
      if (column >= 0) {
        if (rule.defaultScrollingExtentPx) {
          scrolling->setWidthFromPixels(column, m_workspace->scrollViewportExtent(), *rule.defaultScrollingExtentPx);
        } else if (rule.defaultScrollingExtent) {
          scrolling->setWidthFraction(column, *rule.defaultScrollingExtent);
        }
        m_workspace->markArrange();
      }
    }
    if (defaultExtentChanged && !tiled()) {
      m_savedScrollingExtentPx = rule.defaultScrollingExtentPx;
      m_savedScrollingExtent = rule.defaultScrollingExtent;
    }

    if (!inScratchpad && !floatingGeometryAppliedOnTransition && (floatingWidthChanged || floatingHeightChanged)) {
      if (!tiled()) {
        const wlr_box usable = floatingUsableArea();
        const SizeHints hints = sizeHints();
        auto [width, height] = floatingSize();
        if (floatingWidthChanged) {
          if (rule.defaultFloatingWidthPx) {
            width = clampWidth(*rule.defaultFloatingWidthPx, hints);
          } else if (rule.defaultFloatingWidth && usable.width > 0) {
            width = clampWidth(floatingFractionSize(*rule.defaultFloatingWidth, usable.width), hints);
          }
        }
        if (floatingHeightChanged) {
          if (rule.defaultFloatingHeightPx) {
            height = clampHeight(*rule.defaultFloatingHeightPx, hints);
          } else if (rule.defaultFloatingHeight && usable.height > 0) {
            height = clampHeight(floatingFractionSize(*rule.defaultFloatingHeight, usable.height), hints);
          }
        }
        if (width > 0 && height > 0) {
          requestFloatingSize(width, height);
          placeInUsableArea();
        }
      } else {
        if (floatingWidthChanged) {
          m_pendingFloatingWidthPx = rule.defaultFloatingWidthPx;
          m_pendingFloatingWidth = rule.defaultFloatingWidth;
        }
        if (floatingHeightChanged) {
          m_pendingFloatingHeightPx = rule.defaultFloatingHeightPx;
          m_pendingFloatingHeight = rule.defaultFloatingHeight;
        }
      }
    }

    if (!inScratchpad && !floatingGeometryAppliedOnTransition && floatingPositionChanged) {
      if (!tiled()) {
        placeInUsableArea(rule.defaultPosition);
      } else {
        m_pendingFloatingPosition = rule.defaultPosition;
      }
    }

    if (!inScratchpad
        && unseenInitialRuleValue(rule.defaultFullscreen, m_initialRuleHistory, &ResolvedWindowRule::defaultFullscreen)
        && *rule.defaultFullscreen
        && !scheduledFullscreen()) {
      setFullscreen(true);
    }

    if (!inScratchpad
        && unseenInitialRuleValue(
            rule.defaultMaximizeToEdges, m_initialRuleHistory, &ResolvedWindowRule::defaultMaximizeToEdges
        )
        && *rule.defaultMaximizeToEdges
        && !maximizedToEdges()) {
      setMaximizedToEdges(true);
    }

    if (!inScratchpad
        && !openingParented()
        && unseenInitialRuleValue(rule.defaultMaximize, m_initialRuleHistory, &ResolvedWindowRule::defaultMaximize)
        && *rule.defaultMaximize
        && !scheduledMaximized()) {
      setMaximized(true);
    }

    // A later initial identity signal compares against every resolution already considered, so it cannot replay an
    // earlier one-shot value over intervening user state. Keep the latest resolution for later parent changes.
    m_initialRules = rule;
    m_initialRuleHistory.push_back(rule);

    // Dynamic effects use the current identity hints, including ones changed after map.
    applyDynamicRules();
  }

  void View::refreshStartupRuleEffects() {
    m_rulesGeneration = 0;
    if (mapped()) {
      applyDynamicRules();
    }
  }

  void View::refreshStateRuleEffects() {
    syncMinimizeEligibility();
    if (mapped() && m_appliedRuleState != ruleState()) {
      applyDynamicRules();
    }
  }

  WindowRuleState View::ruleState() const {
    return {
        .focused = m_borderFocusedState,
        .floating = !tiled(),
        .maximizedToEdges = maximizedToEdges(),
        .pinned = placedPinned(),
        .scratchpad = m_inScratchpad,
        .alone = isAloneInLayout(),
        .onlyWindow = isOnlyWindowOnWorkspace(),
        .dialog = shellParent() != nullptr,
        .castTarget = m_model.ports.activity->viewCaptured(*this),
        .layout = m_workspace != nullptr ? std::optional{m_workspace->layoutMode()} : std::nullopt,
    };
  }

  const ResolvedWindowRule& View::resolvedRules() {
    const std::optional<std::string_view> ruleAppId = ruleText(appId());
    const std::optional<std::string_view> ruleTitle = ruleText(title());
    const uint64_t generation = configStore().generation();
    const WindowRuleState state = ruleState();

    // An unset identity string is a distinct key from an empty one: only the latter matches a pattern accepting the
    // empty string, so a client that replaces a missing title with an empty one must re-resolve.
    if (m_rulesGeneration == generation
        && m_rulesState == state
        && m_rulesAppId == ruleAppId
        && m_rulesTitle == ruleTitle
        && m_rulesXdgTag == m_xdgTag
        && m_rulesContentType == m_contentType) {
      return m_rules;
    }

    m_rules = resolveWindowRules(
        config(), ruleAppId, ruleTitle, m_xdgTag, m_contentType, state, m_model.animation.uptimeMs()
    );
    m_rulesGeneration = generation;
    m_rulesState = state;
    m_rulesAppId = ruleAppId;
    m_rulesTitle = ruleTitle;
    m_rulesXdgTag = m_xdgTag;
    m_rulesContentType = m_contentType;
    return m_rules;
  }

  void View::refreshEffectSelection() {
    applyDynamicRules();
    scheduleFrame();
    m_model.ports.events->windowsChanged();
  }

  void View::onEffectSelectionIdle(void* data) {
    auto* view = static_cast<View*>(data);
    view->m_effectSelectionIdle = nullptr;
    if (view->mapped()) {
      view->refreshEffectSelection();
    }
    view->m_model.ports.events->settleInputCleared();
  }

  void View::applyDynamicRules(const ResolvedWindowRule* resolved) {
    const bool frame = m_model.animation.handlingOutputFrame();
    if (!frame && m_effectSelectionIdle != nullptr) {
      wl_event_source_remove(m_effectSelectionIdle);
      m_effectSelectionIdle = nullptr;
      m_model.ports.events->settleInputCleared();
    }
    const ResolvedWindowRule& rule = resolved != nullptr ? *resolved : resolvedRules();
    m_appliedRuleState = ruleState();
    if (const bool allowed = rule.allowShortcutsInhibit.value_or(true); allowed != m_allowShortcutsInhibit) {
      m_allowShortcutsInhibit = allowed;
      m_model.ports.events->refreshKeyboardShortcutsInhibitors();
    }
    const std::optional<TitleBarMode> titleBarMode = rule.titleBar;
    if (m_titleBarMode != titleBarMode) {
      m_titleBarMode = titleBarMode;
      refreshTitleBar();
    }
    if (m_titleBarButtons != rule.titleBarButtons) {
      m_titleBarButtons = rule.titleBarButtons;
      syncTitleBarButtons();
    }
    // Tile spacing stays on the global border width, so a decoration change redraws this window without an arrange.
    const int oldRadius = m_decoration.cornerRadius();
    const bool cardFrame = m_cardFrame.value_or(false) && !wantsTitleBar(titleBarModeFor(rule.titleBar, m_workspace));
    const bool ringChanged = m_decoration.applyRule(rule, cardFrame);
    const auto resolve = [&](EffectKind kind, const std::string& fallback, const std::optional<std::string>& selected) {
      EffectSlot& slot = m_effects.slot(kind);
      const std::string& selector = selected ? *selected : fallback;
      const auto source = selected ? EffectSelectorSource::Rule : EffectSelectorSource::Default;
      if (frame) {
        if (slot.configuredSelector == selector && slot.configuredSource == source) {
          return;
        }
        if ((!selector.empty() && selector != kEffectOff) || !slot.name.empty() || !slot.pool.empty()) {
          if (m_effectSelectionIdle == nullptr) {
            m_effectSelectionIdle =
                wl_event_loop_add_idle(wl_display_get_event_loop(m_model.device.display()), onEffectSelectionIdle, this);
            if (m_effectSelectionIdle == nullptr) {
              kLog.error("failed to defer effect selection after a frame-time rule change");
            }
          }
          return;
        }
        // Empty/off selectors need no allocation policy or idle source.
      }
      const auto before = std::tuple(slot.name, slot.pool, slot.source(), slot.suppressed);
      slot.configuredSelector = selector;
      slot.configuredSource = source;
      if (!frame) {
        m_model.effectSlots.resolve(slot, kind, mapped());
      }
      if (mapped() && before != std::tuple(slot.name, slot.pool, slot.source(), slot.suppressed)) {
        scheduleFrame();
        m_model.ports.events->windowsChanged();
      }
    };
    resolve(EffectKind::Border, config().effects.border, rule.borderEffect);
    resolve(EffectKind::Window, config().effects.window, rule.windowEffect);
    m_effects.syncNames(config().effects);
    const bool paddingChanged = m_decoration.setBorderPadding(m_effects.borderPadding());
    if (ringChanged || paddingChanged) {
      updateBorderGeometry();
      applyCornerRadius();
      updateShadow();
    }
    if (paddingChanged || oldRadius != m_decoration.cornerRadius()) {
      // Overview cards lay their rings out from the padding and radius too.
      if (OverviewPort& overview = *m_model.ports.overview; overview.active()) {
        overview.onViewPresentationChanged(this);
        scheduleFrame();
      }
    }
    const ColorSettings::Border& colors = m_decoration.borderColors();
    const std::array<float, 4>& targetBorder = m_borderFocusedState ? colors.focused : colors.unfocused;
    const auto& borderAnimation = config().animation.border;
    if (mapped() && m_borderColorAnim.animating() && borderAnimation.enabled) {
      if (m_borderColorAnim.target() != targetBorder) {
        m_borderColorAnim.retarget(targetBorder, borderAnimation.durationMs, borderAnimation.curve);
        scheduleFrame();
      }
    } else {
      m_borderColorAnim.snap(targetBorder);
      m_decoration.setBorderColor(m_borderFocusedState, effectiveOpacity());
    }
    if (m_contentTree != nullptr
        && !wlr_scene_node_set_surface_opaque_region_ignored(&m_contentTree->node, rule.ignoreOpaqueRegion.value_or(false))) {
      kLog.error("failed to store the opaque-region rule");
    }
    const float newOpacity = rule.opacity ? static_cast<float>(*rule.opacity) : 1.0F;
    if (newOpacity != m_ruleOpacity) {
      m_ruleOpacity = newOpacity;
      setFadeAlpha(m_fadeAlpha); // refresh effective opacity
    }
    if (const bool backgroundRender = rule.backgroundRender.value_or(false); backgroundRender != m_backgroundRender) {
      m_backgroundRender = backgroundRender;
      m_model.ports.activity->scheduleSuspensionSync();
    }
    if (const qos::Rule qosRule = rule.qos.value_or(qos::Rule::Normal); qosRule != m_qosRule) {
      m_qosRule = qosRule;
      m_model.ports.activity->scheduleQos();
    }
    m_presentation.setFullscreenOpaque(fullscreenOpaque());
    syncOverBlack();
    updateBlur();
    // updateBlur creates the full node box. Re-apply the owning output's clip immediately, because focus, title, and
    // app-id rule refreshes do not necessarily produce a later surface commit or layout pass.
    if (m_workspace != nullptr) {
      m_workspace->syncViewPresentation(this);
    }
    if (mapped()) {
      // Static effects and frozen clocks may never trigger another animation tick.
      syncAnimationEffects();
      m_model.ports.outputPolicy->refreshOutputPolicies();
    }
  }
} // namespace andromeda
