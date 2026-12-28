#include "workspace/displaced_windows.h"

#include "config/store.h"
#include "core/log.h"
#include "core/render_device.h"
#include "layer/layer_surfaces.h"
#include "layout/scrolling.h"
#include "model/focus_port.h"
#include "model/model_context.h"
#include "model/model_events.h"
#include "model/model_ports.h"
#include "output/identity.h"
#include "output/output.h"
#include "output/screens.h"
#include "view/view.h"
#include "view/windows.h"
#include "wlr.h"
#include "workspace/displaced_workspace.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <utility>

namespace andromeda {

  namespace {
    constexpr Logger kLog("server");
  }

  DisplacedWindows::DisplacedWindows(const ModelContext& model) : m_model(model) {}

  void DisplacedWindows::evacuate(Output* source, Output* destination, bool joinActive) {
    if (source == nullptr || source == destination) {
      return;
    }
    WorkspaceGroup* sourceGroup = source->workspaceGroup();
    Workspace* targetWorkspace = destination != nullptr && destination->workspaceGroup() != nullptr
        ? destination->workspaceGroup()->active()
        : nullptr;
    if (sourceGroup != nullptr) {
      for (size_t index = 0; index < sourceGroup->workspaceCount(); ++index) {
        sourceGroup->workspaceAt(index)->invalidateLaunchReservations();
      }
    }
    const wlr_box sourceBox = source->layoutBox();
    const char* sourceName = source->wlr()->name;
    if (sourceGroup != nullptr
        && sourceGroup->active() != nullptr
        && !sourceGroup->active()->displacedWorkspace()
        && sourceName != nullptr) {
      const auto existing = std::ranges::find_if(m_selections, [sourceName](const auto& selection) {
        return selection.outputName == sourceName;
      });
      if (existing == m_selections.end()) {
        m_selections.push_back({
            .outputName = sourceName,
            .workspaceName = sourceGroup->active()->name(),
            .workspaceIndex = sourceGroup->active()->index(),
            .workspaceNamed = sourceGroup->active()->named(),
        });
      }
    }
    const auto rememberWorkspace = [this](Workspace* workspace, Output* output, bool tiledOnly) {
      std::shared_ptr<const DisplacedWorkspace> origin = workspace->displacedWorkspace();
      if (!origin) {
        const OutputIdentity identity = output->identity();
        origin = std::make_shared<const DisplacedWorkspace>(DisplacedWorkspace{
            .outputName = std::string(identity.connector),
            .outputMake = std::string(identity.make),
            .outputModel = std::string(identity.model),
            .outputSerial = std::string(identity.serial),
            .workspaceName = workspace->name(),
            .workspaceIndex = workspace->index(),
            .workspaceNamed = workspace->named(),
            .configGeneration = configStore().generation(),
            .layoutModeOverride = workspace->layoutModeOverride(),
        });
      }
      const wlr_box outputBox = output->layoutBox();
      const LayoutCapture capture = workspace->scrollingLayout() != nullptr
          ? workspace->scrollingLayout()->captureStateForViewport(workspace->scrollViewportExtent())
          : workspace->layout().captureState();
      for (const auto& view : m_model.windows.registry().placementRoots()) {
        if (view->workspace() != workspace || view->displacedHome()) {
          continue;
        }
        const auto member = std::ranges::find_if(capture.members, [view = view.get()](const LayoutMember& entry) {
          return entry.view == view;
        });
        if (tiledOnly && member == capture.members.end()) {
          continue;
        }
        if (view->floating()) {
          view->rememberFloatingPosition();
        }
        View::DisplacedHome home{
            .outputName = origin->outputName,
            .workspaceName = origin->workspaceName,
            .workspaceIndex = origin->workspaceIndex,
            .workspaceNamed = origin->workspaceNamed,
            .layoutSnapshot = nullptr,
            .layoutMember = 0,
            .ownsNamedScrollingColumnExtent = view->m_ownsNamedScrollingColumnExtent,
            .pendingNamedScrollingColumnExtentPx = std::nullopt,
            .pendingNamedScrollingColumnExtent = std::nullopt,
            .layoutModeOverride = workspace->layoutModeOverride(),
            .floatingOutputPosition = std::nullopt,
            .configGeneration = configStore().generation(),
            .layoutProtectionOnly = tiledOnly,
            .workspaceOrigin = origin,
        };
        if (view->floating() && outputBox.width > 0 && outputBox.height > 0) {
          home.floatingOutputPosition = {{
              static_cast<double>(view->layoutTargetX() - outputBox.x) / outputBox.width,
              static_cast<double>(view->layoutTargetY() - outputBox.y) / outputBox.height,
          }};
        }
        if (member != capture.members.end()) {
          home.layoutSnapshot = capture.snapshot;
          home.layoutMember = member->id;
        }
        view->markDisplaced(std::move(home));
      }
      return origin;
    };

    if (sourceGroup != nullptr) {
      std::vector<View*> leaving;
      for (const auto& view : m_model.windows.registry().placementRoots()) {
        Workspace* workspace = view->workspace();
        if (workspace == nullptr || workspace->group() != sourceGroup) {
          continue;
        }
        leaving.push_back(view.get());
      }

      struct EvacuatedWorkspace {
        std::shared_ptr<WorkspaceLaunchAnchor> source;
        std::shared_ptr<const DisplacedWorkspace> origin;
        ResolvedLayoutConfig layout;
        std::optional<LayoutMode> layoutOverride;
        LayoutCapture capture;
        std::vector<View*> views;
        View* focused = nullptr;
      };
      std::vector<EvacuatedWorkspace> workspaces;
      // Capture every source before moving a view. Reservation anchors keep
      // dynamic reconciliation from deleting the batches still being moved.
      for (size_t index = 0; index < sourceGroup->workspaceCount(); ++index) {
        Workspace* workspace = sourceGroup->workspaceAt(index);
        refresh(*workspace);
        EvacuatedWorkspace batch{
            .source = workspace->reserveForLaunch(),
            .origin = rememberWorkspace(workspace, source, false),
            .layout = workspace->layoutConfig(),
            .layoutOverride = workspace->layoutModeOverride(),
            .capture = workspace->scrollingLayout() != nullptr
                ? workspace->scrollingLayout()->captureStateForViewport(workspace->scrollViewportExtent())
                : workspace->layout().captureState(),
            .views = {},
            .focused = workspace->focusedView(),
        };
        for (View* view : leaving) {
          if (view->workspace() == workspace) {
            batch.views.push_back(view);
          }
        }
        if (!batch.views.empty()) {
          workspaces.push_back(std::move(batch));
        }
      }

      bool protectedFallback = false;
      for (const EvacuatedWorkspace& batch : workspaces) {
        const bool hasOrdinaryViews =
            std::ranges::any_of(batch.views, [](const View* view) { return !view->pinned(); });
        const bool join = joinActive && targetWorkspace != nullptr;
        Workspace* refuge = hasOrdinaryViews && !join ? refugeFor(batch.origin, destination, source) : targetWorkspace;
        // A joined active workspace keeps its own layout, even when it is itself a refuge.
        const bool separate = !join && refuge != nullptr && refuge->displacedWorkspace() != nullptr;
        const auto hold = refuge != nullptr ? refuge->reserveForLaunch() : nullptr;
        bool capturedLayout = false;
        if (separate) {
          refuge->applyLayoutConfig(batch.layout);
          if (batch.layoutOverride) {
            refuge->overrideLayoutMode(*batch.layoutOverride);
          }
          capturedLayout = batch.capture.snapshot != nullptr
              && refuge->layout().restoreState(*batch.capture.snapshot, batch.capture.members);
        } else if (refuge != nullptr && !protectedFallback) {
          // Only exhausted inventories need to mix with a native workspace.
          // Keep its clean layout available for the existing restore path.
          rememberWorkspace(refuge, refuge->group()->output(), true);
          protectedFallback = true;
        }
        for (View* view : batch.views) {
          if (view->displacedHome() && view->displacedHome()->layoutProtectionOnly) {
            View::DisplacedHome home = *view->displacedHome();
            home.layoutProtectionOnly = false;
            view->markDisplaced(std::move(home));
          }
          const bool floating = view->floating();
          Workspace* target = view->pinned() ? targetWorkspace : refuge;
          if (target != nullptr && target->group() != nullptr && target->group()->output() != nullptr) {
            view->remapRestoreBoxes(sourceBox, target->group()->output()->layoutBox());
          }
          view->setWorkspace(target, !capturedLayout || target != refuge);
          if (floating && target != nullptr) {
            view->restoreFloatingPosition(false);
          }
        }
        if (separate) {
          refuge->setFocusedView(batch.focused);
          if (capturedLayout && refuge->scrollingLayout() != nullptr) {
            refuge->scrollingLayout()->restoreSnapshotViewport(
                *batch.capture.snapshot, refuge->scrollViewportExtent(), false
            );
          }
          refuge->markArrange(false);
        }
      }
    }
    if (m_model.windows.scratchpads() != nullptr) {
      m_model.windows.scratchpads()->moveOutput(source, destination);
    }
    if (sourceGroup != nullptr) {
      // A disabled output draws no frame to finish its now-empty layouts.
      sourceGroup->reconcileDynamic();
      sourceGroup->flushArrange();
    }
  }

  void DisplacedWindows::refresh(Workspace& workspace) {
    const auto& origin = workspace.displacedWorkspace();
    if (!origin) {
      return;
    }
    const auto belongsToOrigin = [&origin](const View::DisplacedHome& home) {
      return home.outputName == origin->outputName
          && home.workspaceName == origin->workspaceName
          && home.workspaceIndex == origin->workspaceIndex
          && home.workspaceNamed == origin->workspaceNamed;
    };
    // An unmapped peer still needs its slot in the original complete snapshot.
    // Otherwise the live temporary layout is authoritative, including edits
    // and new members made while the original output was absent.
    if (std::ranges::any_of(m_model.windows.registry().all(), [&belongsToOrigin](const auto& view) {
          return !view->mapped()
              && view->displacedHome()
              && view->displacedHome()->layoutSnapshot
              && belongsToOrigin(*view->displacedHome());
        })) {
      return;
    }
    const LayoutCapture capture = workspace.scrollingLayout() != nullptr
        ? workspace.scrollingLayout()->captureStateForViewport(workspace.scrollViewportExtent())
        : workspace.layout().captureState();
    for (const LayoutMember& member : capture.members) {
      View* view = member.view;
      if (view == nullptr || !view->mapped() || !view->displacedHome() || !belongsToOrigin(*view->displacedHome())) {
        continue;
      }
      View::DisplacedHome home = *view->displacedHome();
      home.layoutSnapshot = capture.snapshot;
      home.layoutMember = member.id;
      home.layoutModeOverride = workspace.layoutModeOverride();
      home.configGeneration = configStore().generation();
      home.ownsNamedScrollingColumnExtent = view->m_ownsNamedScrollingColumnExtent;
      view->markDisplaced(std::move(home));
    }
  }

  Workspace* DisplacedWindows::refugeFor(
      const std::shared_ptr<const DisplacedWorkspace>& home, Output* preferred, Output* excluded
  ) {
    const auto onOutput = [&](Output* output) -> Workspace* {
      if (output == nullptr
          || output == excluded
          || !output->desktopEnabled()
          || !output->wlr()->enabled
          || output->workspaceGroup() == nullptr) {
        return nullptr;
      }
      return output->workspaceGroup()->displacedDestination(home);
    };
    if (Workspace* workspace = onOutput(preferred)) {
      return workspace;
    }
    for (const auto& output : m_model.screens.all()) {
      if (output.get() != preferred) {
        if (Workspace* workspace = onOutput(output.get())) {
          return workspace;
        }
      }
    }
    if (preferred != nullptr
        && preferred != excluded
        && preferred->wlr()->enabled
        && preferred->workspaceGroup() != nullptr) {
      kLog.warn(
          "all enabled outputs reached the workspace limit; merging displaced workspace {} from {}",
          Private{home->workspaceName}, home->outputName
      );
      WorkspaceGroup* group = preferred->workspaceGroup();
      if (!group->active()->displacedWorkspace()) {
        return group->active();
      }
      for (size_t index = 0; index < group->workspaceCount(); ++index) {
        if (!group->workspaceAt(index)->displacedWorkspace()) {
          return group->workspaceAt(index);
        }
      }
    }
    return nullptr;
  }

  // Deferred to idle: outputs come back one at a time, and a returning one has no workspace group until addOutput is
  // done with it.
  void DisplacedWindows::scheduleRestore() {
    if (m_restoreIdle != nullptr) {
      return;
    }
    m_restoreIdle = wl_event_loop_add_idle(wl_display_get_event_loop(m_model.device.display()), onRestoreIdle, this);
    if (m_restoreIdle == nullptr) {
      kLog.error("failed to register displaced window restore idle source");
    }
  }

  void DisplacedWindows::onRestoreIdle(void* data) {
    auto* self = static_cast<DisplacedWindows*>(data);
    self->m_restoreIdle = nullptr;
    self->restore();
  }

  void DisplacedWindows::restore() {
    Output* fallback = m_model.screens.fromWlr(m_model.screens.preferred());
    if (fallback == nullptr) {
      return;
    }
    // A returning output's new mode sets its usable area only at its next frame; scroll anchors restore against it.
    for (const auto& output : m_model.screens.all()) {
      output->flushLayerArrange();
    }
    const auto nativeFallback = [](WorkspaceGroup* group) -> Workspace* {
      if (group->active() != nullptr && !group->active()->displacedWorkspace()) {
        return group->active();
      }
      for (size_t index = 0; index < group->workspaceCount(); ++index) {
        Workspace* workspace = group->workspaceAt(index);
        if (!workspace->displacedWorkspace()) {
          return workspace;
        }
      }
      return nullptr;
    };
    for (const auto& output : m_model.screens.all()) {
      if (WorkspaceGroup* group = output->workspaceGroup()) {
        for (size_t index = 0; index < group->workspaceCount(); ++index) {
          refresh(*group->workspaceAt(index));
        }
      }
    }
    std::vector<View*> displaced;
    for (const auto& entry : m_model.windows.registry().all()) {
      if (entry->displacedHome()) {
        displaced.push_back(entry.get());
      }
    }
    const auto homeIsAvailable = [this](const View* view) {
      const View::DisplacedHome& home = *view->displacedHome();
      Output* output = m_model.screens.fromName(home.outputName);
      return output != nullptr && output->workspaceGroup() != nullptr;
    };
    // Available homes go first, before refugees can occupy their layouts.
    // Within an output, resolving and populating numbered workspaces in order
    // lets a dynamic group create workspace N+1 before it is requested.
    std::ranges::sort(displaced, [homeIsAvailable](const View* lhs, const View* rhs) {
      const View::DisplacedHome& left = *lhs->displacedHome();
      const View::DisplacedHome& right = *rhs->displacedHome();
      const bool leftAvailable = homeIsAvailable(lhs);
      const bool rightAvailable = homeIsAvailable(rhs);
      if (leftAvailable != rightAvailable) {
        return leftAvailable;
      }
      if (leftAvailable && left.layoutProtectionOnly != right.layoutProtectionOnly) {
        return !left.layoutProtectionOnly;
      }
      if (left.outputName != right.outputName) {
        return left.outputName < right.outputName;
      }
      return left.workspaceIndex != right.workspaceIndex ? left.workspaceIndex < right.workspaceIndex
                                                         : left.workspaceName < right.workspaceName;
    });

    struct RestoredViewport {
      std::shared_ptr<const LayoutSnapshot> snapshot;
      Workspace* workspace = nullptr;
      bool geometryUnchanged = false;
    };
    std::vector<RestoredViewport> restoredViewports;
    size_t restored = 0;

    for (size_t first = 0; first < displaced.size();) {
      const View::DisplacedHome groupHome = *displaced[first]->displacedHome();
      size_t last = first + 1;
      while (last < displaced.size()) {
        const View::DisplacedHome& candidate = *displaced[last]->displacedHome();
        if (candidate.outputName != groupHome.outputName
            || candidate.workspaceName != groupHome.workspaceName
            || candidate.workspaceIndex != groupHome.workspaceIndex
            || candidate.workspaceNamed != groupHome.workspaceNamed
            || candidate.layoutProtectionOnly != groupHome.layoutProtectionOnly) {
          break;
        }
        ++last;
      }

      Output* target = m_model.screens.fromName(groupHome.outputName);
      WorkspaceGroup* targetGroup = target != nullptr ? target->workspaceGroup() : nullptr;
      const bool homeAvailable = targetGroup != nullptr;
      Workspace* workspace = nullptr;
      std::shared_ptr<WorkspaceLaunchAnchor> refugeHold;
      if (!homeAvailable) {
        for (size_t index = first; index < last; ++index) {
          View* view = displaced[index];
          if (view->pinned() && view->workspace() == nullptr) {
            view->setWorkspace(fallback->workspaceGroup()->active());
            view->restoreFloatingPosition(false);
            ++restored;
          }
        }
        const bool needsRefuge = std::ranges::any_of(
            displaced.begin() + static_cast<std::ptrdiff_t>(first),
            displaced.begin() + static_cast<std::ptrdiff_t>(last),
            [](const View* view) { return !view->pinned() && view->workspace() == nullptr; }
        );
        if (!needsRefuge) {
          first = last;
          continue;
        }
        workspace = groupHome.workspaceOrigin ? refugeFor(groupHome.workspaceOrigin, fallback)
                                              : fallback->workspaceGroup()->active();
        if (workspace == nullptr || !workspace->displacedWorkspace()) {
          if (workspace != nullptr) {
            for (size_t index = first; index < last; ++index) {
              View* view = displaced[index];
              if (view->workspace() == nullptr) {
                const bool floating = view->floating();
                view->setWorkspace(workspace);
                if (floating) {
                  view->restoreFloatingPosition(false);
                }
                ++restored;
              }
            }
          }
          first = last;
          continue;
        }
        refugeHold = workspace->reserveForLaunch();
        targetGroup = workspace->group();
        target = targetGroup->output();
      } else if (groupHome.workspaceNamed) {
        workspace = targetGroup->workspaceNamed(groupHome.workspaceName);
      } else {
        if (targetGroup->dynamic()) {
          // A recreated dynamic group starts with its configured names and
          // sentinel. Materialize the saved anonymous position before
          // restoring its surviving windows.
          while (targetGroup->workspaceCount() <= groupHome.workspaceIndex) {
            if (targetGroup->insertDynamicWorkspace(targetGroup->workspaceCount()) == nullptr) {
              break;
            }
          }
        }
        workspace = targetGroup->workspaceAt(groupHome.workspaceIndex);
        if (targetGroup->dynamic() && workspace != nullptr && (workspace->named() || workspace->displacedWorkspace())) {
          workspace = targetGroup->insertDynamicWorkspace(groupHome.workspaceIndex);
        }
      }
      if (workspace != nullptr && workspace->displacedWorkspace() && homeAvailable) {
        workspace = nullptr;
      }
      const bool selectorMatched = workspace != nullptr;
      if (workspace == nullptr) {
        workspace = nativeFallback(targetGroup);
      }
      if (workspace == nullptr) {
        first = last;
        continue;
      }
      const auto applyPendingNamedScrollingColumnExtent = [workspace](View* view, const View::DisplacedHome& home) {
        if ((!home.pendingNamedScrollingColumnExtentPx && !home.pendingNamedScrollingColumnExtent)
            || !view->namedScrollingColumnName()) {
          return;
        }
        ScrollingLayout* scrolling = workspace->scrollingLayout();
        const int column = scrolling != nullptr ? scrolling->columnOf(view) : -1;
        if (column >= 0) {
          if (home.pendingNamedScrollingColumnExtentPx) {
            scrolling->setWidthFromPixels(
                column, workspace->scrollViewportExtent(), *home.pendingNamedScrollingColumnExtentPx
            );
          } else if (home.pendingNamedScrollingColumnExtent) {
            scrolling->setWidthFraction(column, *home.pendingNamedScrollingColumnExtent);
          }
          workspace->markArrange(false);
        }
      };

      struct SnapshotCandidate {
        std::shared_ptr<const LayoutSnapshot> snapshot;
        std::vector<View*> views;
        View::DisplacedHome representative;
      };
      std::vector<SnapshotCandidate> candidates;
      if (selectorMatched) {
        for (size_t index = first; index < last; ++index) {
          View* view = displaced[index];
          const View::DisplacedHome& home = *view->displacedHome();
          if (!view->tiled() || home.layoutSnapshot == nullptr) {
            continue;
          }
          auto candidate = std::ranges::find_if(candidates, [&home](const SnapshotCandidate& entry) {
            return entry.snapshot.get() == home.layoutSnapshot.get();
          });
          if (candidate == candidates.end()) {
            candidates.push_back({
                .snapshot = home.layoutSnapshot,
                .views = {},
                .representative = home,
            });
            candidate = std::prev(candidates.end());
          }
          candidate->views.push_back(view);
        }
      }

      SnapshotCandidate* exact = nullptr;
      for (SnapshotCandidate& candidate : candidates) {
        if (exact == nullptr
            || candidate.views.size() > exact->views.size()
            || (candidate.views.size() == exact->views.size()
                && candidate.snapshot->memberCount() > exact->snapshot->memberCount())) {
          exact = &candidate;
        }
      }
      if (exact != nullptr
          && workspace->layoutMode() != exact->snapshot->mode()
          && exact->representative.layoutModeOverride.has_value()
          && *exact->representative.layoutModeOverride == exact->snapshot->mode()
          && exact->representative.configGeneration == configStore().generation()) {
        workspace->overrideLayoutMode(*exact->representative.layoutModeOverride);
      }
      if (exact != nullptr && workspace->layoutMode() != exact->snapshot->mode()) {
        exact = nullptr;
      }
      const bool snapshotMemberIsUnmapped = exact != nullptr
          && std::ranges::any_of(displaced.begin() + static_cast<std::ptrdiff_t>(first),
                                 displaced.begin() + static_cast<std::ptrdiff_t>(last), [exact](const View* view) {
                                   const auto& home = view->displacedHome();
                                   return !view->mapped()
                                       && home.has_value()
                                       && home->layoutSnapshot.get() == exact->snapshot.get();
                                 });

      std::vector<View*> exactViews;
      if (exact != nullptr) {
        for (View* view : exact->views) {
          const bool ownsNamedScrollingColumnExtent = view->displacedHome()->ownsNamedScrollingColumnExtent;
          view->setWorkspace(workspace, false);
          view->m_ownsNamedScrollingColumnExtent = ownsNamedScrollingColumnExtent;
          if (view->workspace() == workspace && view->mapped() && view->tiled()) {
            exactViews.push_back(view);
          }
        }
      }

      if (exact != nullptr && !exactViews.empty()) {
        std::vector<View*> previousOrder;
        for (const Column& column : workspace->layout().columns()) {
          for (View* view : column.views) {
            if (view != nullptr && std::ranges::find(previousOrder, view) == previousOrder.end()) {
              previousOrder.push_back(view);
            }
          }
        }
        for (View* view : previousOrder) {
          if (view->workspace() == workspace && workspace->layout().columnOf(view) >= 0) {
            workspace->layoutDetach(view, false);
          }
        }

        std::vector<LayoutMember> members;
        members.reserve(exactViews.size());
        for (View* view : exactViews) {
          const View::DisplacedHome& home = *view->displacedHome();
          members.push_back({.id = home.layoutMember, .view = view});
        }
        const bool restoredState = workspace->layout().restoreState(*exact->snapshot, members);
        for (View* view : previousOrder) {
          if (view->workspace() == workspace && view->mapped() && view->tiled()) {
            workspace->layoutAttach(view);
          }
        }
        if (!restoredState) {
          for (View* view : exactViews) {
            if (view->workspace() == workspace && view->mapped() && view->tiled()) {
              workspace->layoutAttach(view);
            }
          }
        } else {
          if (workspace->scrollingLayout() != nullptr) {
            restoredViewports.push_back({
                .snapshot = exact->snapshot,
                .workspace = workspace,
                .geometryUnchanged = exact->representative.configGeneration == configStore().generation(),
            });
          }
          workspace->markArrange(false);
        }
        for (View* view : exactViews) {
          applyPendingNamedScrollingColumnExtent(view, *view->displacedHome());
        }
        restored += exactViews.size();
      }

      const bool foreignRefugeesRemain =
          std::ranges::any_of(m_model.windows.registry().all(), [&groupHome, workspace](const auto& entry) {
            const auto& home = entry->displacedHome();
            return entry->workspace() == workspace && home.has_value() && home->outputName != groupHome.outputName;
          });
      const bool retainLayoutProtection =
          exact != nullptr && exact->representative.layoutProtectionOnly && foreignRefugeesRemain;
      const auto retainHome = [exact, retainLayoutProtection, snapshotMemberIsUnmapped, selectorMatched, workspace,
                               homeAvailable](const View* view) {
        const auto& home = view->displacedHome();
        if (!home) {
          return false;
        }
        return !homeAvailable
            || (retainLayoutProtection && home->layoutProtectionOnly)
            || (snapshotMemberIsUnmapped && home->layoutSnapshot.get() == exact->snapshot.get())
            || (!view->mapped()
                && selectorMatched
                && home->layoutSnapshot != nullptr
                && workspace->layoutMode() == home->layoutSnapshot->mode());
      };

      for (size_t index = first; index < last; ++index) {
        View* view = displaced[index];
        if (!homeAvailable && view->pinned()) {
          continue;
        }
        if (std::ranges::find(exactViews, view) != exactViews.end()) {
          if (!retainHome(view)) {
            view->clearDisplaced();
          }
          continue;
        }
        const View::DisplacedHome home = *view->displacedHome();
        const bool floating = view->floating();
        if (!retainHome(view)) {
          view->clearDisplaced();
        }
        const bool moved = view->workspace() != workspace;
        if (moved) {
          if (const Output* from = view->workspace() != nullptr && view->workspace()->group() != nullptr
                  ? view->workspace()->group()->output()
                  : nullptr;
              from != nullptr && target != nullptr) {
            view->remapRestoreBoxes(from->layoutBox(), target->layoutBox());
          }
          view->setWorkspace(workspace);
        }
        applyPendingNamedScrollingColumnExtent(view, home);
        if (floating && home.floatingOutputPosition && target != nullptr) {
          const wlr_box outputBox = target->layoutBox();
          if (outputBox.width > 0 && outputBox.height > 0) {
            view->cancelPositionAnimation();
            // The fractions are proportional to the output box; on a smaller output the result can resolve outside
            // the grabbable margin, so the placement is clamped like any other restore.
            const FloatingPoint restored{
                .x = outputBox.x + static_cast<int>(std::lround((*home.floatingOutputPosition)[0] * outputBox.width)),
                .y = outputBox.y + static_cast<int>(std::lround((*home.floatingOutputPosition)[1] * outputBox.height)),
            };
            const FloatingPoint origin = view->grabbableOrigin(restored, view->floatingUsableArea());
            view->setPosition(origin.x, origin.y);
          }
        } else if (floating && moved) {
          view->restoreFloatingPosition(true);
        }
        restored += moved ? 1 : 0;
      }

      first = last;
    }

    if (m_model.windows.scratchpads() != nullptr) {
      restored += m_model.windows.scratchpads()->restoreDisplaced(fallback);
    }

    // A fixed-size client can finish mapping while every output is absent. It never had a workspace, so it has no
    // displaced home for the restore pass above to find. Scratchpad entries are intentionally workspace-less; attach
    // every other mapped orphan once an output can own it.
    WorkspaceGroup* fallbackGroup = fallback->workspaceGroup();
    Workspace* refuge = fallbackGroup != nullptr ? fallbackGroup->active() : nullptr;
    if (refuge != nullptr) {
      for (const auto& entry : m_model.windows.registry().placementRoots()) {
        View* view = entry.get();
        if (!view->mapped()
            || view->workspace() != nullptr
            || (m_model.windows.scratchpads() != nullptr && m_model.windows.scratchpads()->contains(view))) {
          continue;
        }
        const bool floating = view->floating();
        const bool positioned = view->m_positioned;
        const ResolvedWindowRule rule = view->resolvedRules();
        if (!view->attachToAvailableWorkspace(rule, LayoutAttachOrigin::ExistingView)) {
          continue;
        }
        if (floating) {
          if (positioned) {
            view->restoreFloatingPosition(false);
          } else {
            view->placeInUsableArea(rule.defaultPosition);
          }
          if (Workspace* workspace = view->workspace()) {
            workspace->syncViewPresentation(view);
          }
        }
        ++restored;
      }
    }

    bool workspaceSelectionRestored = false;
    for (auto selection = m_selections.begin(); selection != m_selections.end();) {
      Output* output = m_model.screens.fromName(selection->outputName);
      WorkspaceGroup* group = output != nullptr ? output->workspaceGroup() : nullptr;
      if (group == nullptr) {
        ++selection;
        continue;
      }

      Workspace* workspace = selection->workspaceNamed ? group->workspaceNamed(selection->workspaceName) : nullptr;
      if (!selection->workspaceNamed && group->dynamic()) {
        while (group->workspaceCount() <= selection->workspaceIndex) {
          if (group->insertDynamicWorkspace(group->workspaceCount()) == nullptr) {
            break;
          }
        }
        workspace = group->workspaceAt(selection->workspaceIndex);
        if (workspace != nullptr && (workspace->named() || workspace->displacedWorkspace())) {
          Workspace* inserted = group->insertDynamicWorkspace(selection->workspaceIndex);
          workspace = inserted != nullptr ? inserted : group->active();
        }
      }
      if (workspace == nullptr && group->workspaceCount() > 0) {
        workspace = group->workspaceAt(std::min(selection->workspaceIndex, group->workspaceCount() - 1));
      }
      if (workspace != nullptr && workspace->displacedWorkspace()) {
        workspace = nativeFallback(group);
      }
      if (workspace == nullptr) {
        ++selection;
        continue;
      }
      group->activate(workspace, false);
      selection = m_selections.erase(selection);
      workspaceSelectionRestored = true;
    }

    if (restored > 0) {
      kLog.info("restored {} displaced windows", restored);
      m_model.windows.refreshScales();
      m_model.layerSurfaces.refreshScales();
    }
    if (restored > 0 || workspaceSelectionRestored) {
      m_model.ports.focus->refocusAfterReplug();
    }

    // Refocus can reveal another scrolling lane. Reapply the snapshot anchor
    // synchronously while both the snapshot and its surviving views are alive.
    for (const RestoredViewport& restoredViewport : restoredViewports) {
      Workspace* workspace = restoredViewport.workspace;
      if (workspace == nullptr || workspace->layoutMode() != restoredViewport.snapshot->mode()) {
        continue;
      }
      if (ScrollingLayout* scrolling = workspace->scrollingLayout(); scrolling != nullptr) {
        scrolling->restoreSnapshotViewport(
            *restoredViewport.snapshot, workspace->scrollViewportExtent(), restoredViewport.geometryUnchanged
        );
      }
      workspace->markArrange(false);
    }
    if (restored > 0 || workspaceSelectionRestored) {
      m_model.ports.events->windowsChanged();
    }
  }

} // namespace andromeda
