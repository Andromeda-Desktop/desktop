#include "wayland/glass_surface.h"
#include "core/input/pointer_axis.h"
#include "core/input/cursor_shape.h"
#include "shell/switcher/window_switcher.h"
#include "config/app_icon_settings.h"

#include "capture/toplevel_thumbnail_capture.h"
#include "compositors/compositor_detect.h"
#include "compositors/compositor_platform.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "core/input/key_modifiers.h"
#include "core/input/key_symbols.h"
#include "core/input/keybind_matcher.h"
#include "core/log.h"
#include "core/ui_phase.h"
#include "i18n/i18n.h"
#include "ipc/ipc_arg_parse.h"
#include "ipc/ipc_service.h"
#include "render/animation/animation_manager.h"
#include "render/animation/motion_service.h"
#include "render/core/renderer.h"
#include "render/render_context.h"
#include "render/scene/input_area.h"
#include "render/scene/input_dispatcher.h"
#include "render/scene/node.h"
#include "ui/surface_shadow.h"
#include "shell/switcher/window_switcher_carousel_style.h"
#include "shell/switcher/window_switcher_compact_style.h"
#include "shell/switcher/window_switcher_membership.h"
#include "shell/switcher/window_switcher_tile.h"
#include "system/app_identity.h"
#include "system/desktop_entry.h"
#include "system/icon_resolver.h"
#include "system/internal_app_metadata.h"
#include "ui/app_icon_colorization.h"
#include "ui/builders.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "util/string_utils.h"
#include "wayland/layer_surface.h"
#include "compositors/shell_wayland_connection.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <limits>
#include <linux/input-event-codes.h>
#include <memory>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <wayland-client-core.h>
#include <wayland-client-protocol.h>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace {

  constexpr Logger kLog("window-switcher");
  constexpr std::size_t kVisibleCards = 5;
  constexpr float kVisibleOpacityThreshold = 0.01F;

  [[nodiscard]] WindowSwitcherStyleLayout computeSwitcherLayout(
      float screenWidth, float screenHeight, float scale, std::size_t windowCount, std::size_t selectedIndex,
      const ShellConfig::WindowSwitcherConfig& config
  ) {
    const WindowSwitcherStyleContext context{
        .screenWidth = screenWidth,
        .screenHeight = screenHeight,
        .scale = scale,
        .windowCount = windowCount,
        .selectedIndex = selectedIndex,
        .showCaption = true,
        .showCount = true,
    };
    if (config.style == ShellConfig::WindowSwitcherStyle::Compact) {
      return computeWindowSwitcherCompactLayout(context);
    }
    return computeWindowSwitcherCarouselLayout(context);
  }

  [[nodiscard]] std::string resolveWindowIconPath(const std::string& appId, IconResolver& iconResolver, int iconSize) {
    if (appId.empty()) {
      return {};
    }

    if (const auto internal = internal_apps::metadataForAppId(appId);
        internal.has_value() && !internal->iconPath.empty()) {
      return internal->iconPath;
    }

    const DesktopEntry desktopEntry = app_identity::resolveRunningDesktopEntry(appId, windowDesktopEntries());
    if (!desktopEntry.icon.empty()) {
      if (const std::string resolved = iconResolver.resolve(desktopEntry.icon, iconSize); !resolved.empty()) {
        return resolved;
      }
    }

    if (const std::string resolved = iconResolver.resolve(appId, iconSize); !resolved.empty()) {
      return resolved;
    }

    return iconResolver.resolve("application-x-executable", iconSize);
  }

  [[nodiscard]] std::string resolveWindowAppLabel(const std::string& appId) {
    if (appId.empty()) {
      return {};
    }
    const DesktopEntry desktopEntry = app_identity::resolveRunningDesktopEntry(appId, windowDesktopEntries());
    if (!desktopEntry.name.empty()) {
      return desktopEntry.name;
    }
    return appId;
  }

  [[nodiscard]] float shellUiScale(const ConfigService* config) noexcept {
    return config != nullptr ? config->config().accessibility.uiScale : 1.0F;
  }

  [[nodiscard]] const WaylandOutput* findOutput(const ShellWaylandConnection& wayland, wl_output* output) {
    for (const auto& entry : wayland.outputs()) {
      if (entry.output == output) {
        return &entry;
      }
    }
    return nullptr;
  }

  [[nodiscard]] std::uintptr_t wlrHandleForToplevel(const ToplevelInfo& info) noexcept {
    if (info.handle != nullptr) {
      return reinterpret_cast<std::uintptr_t>(info.handle);
    }
    return 0;
  }

  [[nodiscard]] std::uintptr_t extHandleForToplevel(const ToplevelInfo& info) noexcept {
    if (info.extHandle != nullptr) {
      return reinterpret_cast<std::uintptr_t>(info.extHandle);
    }
    return 0;
  }

  [[nodiscard]] std::optional<std::string>
  windowIdForToplevelInfo(const CompositorPlatform& platform, const ToplevelInfo& info) {
    if (info.exactIdentity && !info.identifier.empty()) {
      return info.identifier;
    }
    return platform.compositorWindowIdForToplevelInfo(info);
  }

  [[nodiscard]] std::string canonicalWindowId(std::string_view windowId) {
    return std::string(windowId);
  }

  [[nodiscard]] std::string identityKeyForToplevelInfo(const CompositorPlatform& platform, const ToplevelInfo& info) {
    if (const auto windowId = windowIdForToplevelInfo(platform, info); windowId.has_value()) {
      return canonicalWindowId(*windowId);
    }
    return toplevel_identity::wlr(wlrHandleForToplevel(info));
  }

  [[nodiscard]] bool identityKeysEqual(const std::string_view lhs, const std::string_view rhs) { return lhs == rhs; }

  void activateWindowSwitcherEntry(CompositorPlatform& platform, const WindowSwitcherEntry& entry) {
    // Andromeda's exact-id action preserves the switcher's pointer-warp intent without changing taskbar activation.
    if (compositors::isAndromeda() && !entry.windowId.empty()) {
      platform.focusCompositorWindow(entry.windowId, true);
      return;
    }
    // Prefer wlr-foreign-toplevel activate (same path as the taskbar).
    if (entry.closeHandle != 0) {
      auto* handle = reinterpret_cast<zwlr_foreign_toplevel_handle_v1*>(entry.closeHandle);
      if (platform.containsWlrToplevelHandle(handle)) {
        platform.activateToplevel(handle);
        return;
      }
    }
    if (entry.windowId.empty()) {
      return;
    }
    if (zwlr_foreign_toplevel_handle_v1* handle = platform.toplevelHandleForCompositorWindowId(entry.windowId);
        handle != nullptr && platform.containsWlrToplevelHandle(handle)) {
      platform.activateToplevel(handle);
      return;
    }
    platform.focusCompositorWindow(entry.windowId, true);
  }

  [[nodiscard]] std::string identityKeyForEntry(const WindowSwitcherEntry& entry) { return entry.identityKey; }

  [[nodiscard]] std::string currentFocusedWindowKey(const CompositorPlatform& platform) {
    const auto focusedId = platform.focusedCompositorWindowId();
    if (focusedId.has_value()) {
      return canonicalWindowId(*focusedId);
    }

    const auto active = platform.activeToplevel();
    if (!active.has_value() || active->handle == nullptr) {
      return {};
    }
    if (const auto mappedId = platform.compositorWindowIdForToplevel(active->handle); mappedId.has_value()) {
      return canonicalWindowId(*mappedId);
    }
    return toplevel_identity::wlr(reinterpret_cast<std::uintptr_t>(active->handle));
  }

  [[nodiscard]] std::uintptr_t resolveCloseHandle(
      const CompositorPlatform& platform, std::string_view windowId, std::string_view appId, std::string_view title
  ) {
    if (!windowId.empty()) {
      if (zwlr_foreign_toplevel_handle_v1* handle = platform.toplevelHandleForCompositorWindowId(windowId);
          handle != nullptr) {
        return reinterpret_cast<std::uintptr_t>(handle);
      }
    }

    const std::string idLower = StringUtils::toLower(appId);
    for (const auto& info : platform.windowsForApp(idLower, idLower)) {
      if (!windowId.empty()) {
        if (const auto mapped = platform.compositorWindowIdForToplevelInfo(info);
            mapped.has_value() && *mapped == windowId) {
          return wlrHandleForToplevel(info);
        }
      }
      if (!title.empty() && info.title == title) {
        return wlrHandleForToplevel(info);
      }
    }
    return 0;
  }

  [[nodiscard]] std::uintptr_t
  resolveCaptureHandle(const ShellWaylandConnection& wayland, std::string_view appId, std::string_view title) {
    const std::string idLower = StringUtils::toLower(appId);
    const auto windows = wayland.extWindowsForApp(idLower, idLower);
    ext_foreign_toplevel_handle_v1* matched = nullptr;
    for (const auto& info : windows) {
      if (info.extHandle == nullptr || (!title.empty() && info.title != title)) {
        continue;
      }
      if (matched != nullptr) {
        return 0;
      }
      matched = info.extHandle;
    }
    if (matched != nullptr) {
      return reinterpret_cast<std::uintptr_t>(matched);
    }
    if (windows.size() == 1 && windows.front().extHandle != nullptr) {
      return reinterpret_cast<std::uintptr_t>(windows.front().extHandle);
    }
    return 0;
  }

  [[nodiscard]] WindowSwitcherEntry makeEntryFromToplevel(
      const CompositorPlatform& platform, IconResolver& iconResolver, int iconSize, const std::string& appId,
      const ToplevelInfo& info
  ) {
    WindowSwitcherEntry entry;
    if (const auto windowId = windowIdForToplevelInfo(platform, info); windowId.has_value()) {
      entry.windowId = *windowId;
    }
    entry.closeHandle = wlrHandleForToplevel(info);
    entry.minimizeState = info.minimizeState;
    entry.captureHandle = extHandleForToplevel(info);
    entry.appId = info.appId.empty() ? appId : info.appId;
    entry.appLabel = resolveWindowAppLabel(entry.appId);
    entry.title = info.title.empty() ? entry.appLabel : info.title;
    entry.iconPath = resolveWindowIconPath(entry.appId, iconResolver, iconSize);
    return entry;
  }

  struct WindowSwitcherCandidate {
    WindowSwitcherEntry entry;
    std::string workspaceKey;
    std::int32_t sortX = 0;
    std::int32_t sortY = 0;
    std::uint64_t toplevelOrder = 0;
    // Windows with no MRU rank sort after every ranked window.
    std::size_t mruIndex = std::numeric_limits<std::size_t>::max();
  };

  [[nodiscard]] WindowSwitcherEntry makeEntryFromAssignment(
      const CompositorPlatform& platform, const ShellWaylandConnection& wayland, IconResolver& iconResolver, int iconSize,
      const WorkspaceWindowAssignment& assignment
  ) {
    WindowSwitcherEntry entry;
    if (!toplevel_identity::isWlr(assignment.windowId)) {
      entry.windowId = assignment.windowId;
    }
    entry.appId = assignment.appId;
    entry.minimizeState = assignment.minimizeState;
    entry.appLabel = resolveWindowAppLabel(entry.appId);
    entry.title = !assignment.title.empty() ? assignment.title : entry.appLabel;
    entry.iconPath = resolveWindowIconPath(entry.appId, iconResolver, iconSize);
    entry.closeHandle = resolveCloseHandle(platform, entry.windowId, entry.appId, entry.title);
    entry.captureHandle = resolveCaptureHandle(wayland, entry.appId, entry.title);
    return entry;
  }

  void indexLiveToplevelsByIdentity(
      const CompositorPlatform& platform, wl_output* outputFilter, std::unordered_map<std::string, ToplevelInfo>& out
  ) {
    std::unordered_set<std::uintptr_t> seenWlrHandles;
    std::unordered_set<std::uintptr_t> seenExtHandles;

    const auto indexToplevel = [&](const ToplevelInfo& info) {
      const std::uintptr_t wlrHandle = wlrHandleForToplevel(info);
      const std::uintptr_t extHandle = extHandleForToplevel(info);
      if (wlrHandle != 0 && seenWlrHandles.contains(wlrHandle)) {
        return;
      }
      if (extHandle != 0 && seenExtHandles.contains(extHandle)) {
        return;
      }

      const std::string key = identityKeyForToplevelInfo(platform, info);
      if (key.empty()) {
        return;
      }

      if (wlrHandle != 0) {
        seenWlrHandles.insert(wlrHandle);
      }
      if (extHandle != 0) {
        seenExtHandles.insert(extHandle);
      }
      out[key] = info;
    };

    for (const auto& appId : platform.runningAppIds(outputFilter)) {
      const std::string lower = StringUtils::toLower(appId);
      for (const auto& info : platform.enrichedWindowsForApp(lower, lower, outputFilter)) {
        indexToplevel(info);
      }
    }
    for (const auto& info : platform.enrichedWindowsWithoutAppId(outputFilter)) {
      indexToplevel(info);
    }
  }

  // Identity keys of every window the switcher can list right now. Compositors reuse
  // window ids (Hyprland reuses addresses), so MRU ranks must expire with the window.
  [[nodiscard]] std::unordered_set<std::string> liveWindowKeys(const CompositorPlatform& platform) {
    std::unordered_set<std::string> keys;
    keys.reserve(32);
    for (const auto& assignment : platform.workspaceWindowAssignments()) {
      if (std::string key = canonicalWindowId(assignment.windowId); !key.empty()) {
        keys.insert(std::move(key));
      }
    }

    std::unordered_map<std::string, ToplevelInfo> liveToplevelByIdentity;
    indexLiveToplevelsByIdentity(platform, nullptr, liveToplevelByIdentity);
    for (const auto& live : liveToplevelByIdentity) {
      keys.insert(live.first);
    }
    return keys;
  }

  [[nodiscard]] std::optional<std::string>
  focusedWindowAssignmentKey(const CompositorPlatform& platform, wl_output* output) {
    const std::string focusedKey = currentFocusedWindowKey(platform);
    if (focusedKey.empty()) {
      return std::nullopt;
    }
    for (const auto& assignment : platform.workspaceWindowAssignments(output)) {
      if (assignment.workspaceKey.empty() || assignment.windowId.empty()) {
        continue;
      }
      const std::string key = canonicalWindowId(assignment.windowId);
      if (identityKeysEqual(key, focusedKey)) {
        return assignment.workspaceKey;
      }
    }
    return std::nullopt;
  }

  [[nodiscard]] switcher_membership::OutputMembership
  buildOutputMembership(const CompositorPlatform& platform, wl_output* output) {
    switcher_membership::OutputMembership membership;
    membership.workspaces = platform.workspaces(output);
    membership.overlayKeys = platform.openOverlayWorkspaceKeys(output);
    membership.assignments = platform.workspaceWindowAssignments(output);
    const bool hasActive =
        std::ranges::any_of(membership.workspaces, [](const Workspace& workspace) { return workspace.active; });
    // Without an active workspace the focus is the only hint of what the user sees.
    if (!hasActive) {
      membership.focusedKey = focusedWindowAssignmentKey(platform, output).value_or(std::string{});
    }
    return membership;
  }

  [[nodiscard]] std::vector<switcher_membership::OutputMembership> collectOutputMemberships(
      const CompositorPlatform& platform, const ShellWaylandConnection& wayland, wl_output* outputFilter
  ) {
    std::vector<switcher_membership::OutputMembership> memberships;
    const auto appendForOutput = [&](wl_output* output) {
      if (output != nullptr) {
        memberships.push_back(buildOutputMembership(platform, output));
      }
    };

    if (outputFilter != nullptr) {
      appendForOutput(outputFilter);
      return memberships;
    }
    memberships.reserve(wayland.outputs().size());
    for (const auto& output : wayland.outputs()) {
      appendForOutput(output.output);
    }
    return memberships;
  }

  [[nodiscard]] std::vector<WorkspaceWindowAssignment> collectSwitcherAssignments(
      const CompositorPlatform& platform, const ShellWaylandConnection& wayland, wl_output* outputFilter,
      bool currentWorkspaceOnly, bool& membershipFilterApplied
  ) {
    membershipFilterApplied = false;
    if (!currentWorkspaceOnly) {
      return platform.workspaceWindowAssignments(outputFilter);
    }

    const std::vector<switcher_membership::OutputMembership> memberships =
        collectOutputMemberships(platform, wayland, outputFilter);
    // No output reports assignments: turning the filter on would then hide every window,
    // since the switcher drops the toplevels it has no assignment for. Better unfiltered.
    if (!switcher_membership::hasWorkspaceMembershipData(memberships)) {
      return platform.workspaceWindowAssignments(outputFilter);
    }

    membershipFilterApplied = true;
    return switcher_membership::assignmentsOnVisibleWorkspaces(memberships);
  }

  void buildWindowEntries(
      const CompositorPlatform& platform, const ShellWaylandConnection& wayland, IconResolver& iconResolver, int iconSize,
      wl_output* outputFilter, std::vector<WindowSwitcherEntry>& out, const std::string& focusedKey,
      const std::deque<std::string>* mruKeys, bool currentWorkspaceOnly
  ) {
    bool membershipFilterApplied = false;
    const std::vector<WorkspaceWindowAssignment> assignments =
        collectSwitcherAssignments(platform, wayland, outputFilter, currentWorkspaceOnly, membershipFilterApplied);

    std::unordered_map<std::string, WorkspaceWindowAssignment> assignmentByIdentity;
    assignmentByIdentity.reserve(assignments.size());
    for (const auto& assignment : assignments) {
      const std::string key = canonicalWindowId(assignment.windowId);
      if (key.empty()) {
        continue;
      }
      assignmentByIdentity.try_emplace(key, assignment);
    }

    std::unordered_map<std::string, ToplevelInfo> liveToplevelByIdentity;
    indexLiveToplevelsByIdentity(platform, outputFilter, liveToplevelByIdentity);

    std::unordered_set<std::string> seenKeys;
    std::vector<WindowSwitcherCandidate> candidates;
    candidates.reserve(assignmentByIdentity.size() + liveToplevelByIdentity.size());

    // Empty while MRU ordering is off, which leaves every candidate at rank max.
    std::unordered_map<std::string_view, std::size_t> mruRanks;
    if (mruKeys != nullptr) {
      mruRanks.reserve(mruKeys->size());
      for (std::size_t i = 0; i < mruKeys->size(); ++i) {
        mruRanks.try_emplace((*mruKeys)[i], i);
      }
    }

    auto addCandidate = [&](WindowSwitcherCandidate candidate, const std::string& key) {
      if (key.empty() || seenKeys.contains(key)) {
        return;
      }
      seenKeys.insert(key);
      candidate.entry.identityKey = key;
      if (const auto rank = mruRanks.find(key); rank != mruRanks.end()) {
        candidate.mruIndex = rank->second;
      }
      candidates.push_back(std::move(candidate));
    };

    for (const auto& [key, assignment] : assignmentByIdentity) {
      WindowSwitcherCandidate candidate;
      candidate.entry = makeEntryFromAssignment(platform, wayland, iconResolver, iconSize, assignment);
      candidate.workspaceKey = assignment.workspaceKey;
      candidate.sortX = assignment.x;
      candidate.sortY = assignment.y;
      if (const auto live = liveToplevelByIdentity.find(key); live != liveToplevelByIdentity.end()) {
        candidate.entry.minimizeState = live->second.minimizeState;
        if (!live->second.title.empty()) {
          candidate.entry.title = live->second.title;
        }
        if (const std::uintptr_t wlrHandle = wlrHandleForToplevel(live->second); wlrHandle != 0) {
          candidate.entry.closeHandle = wlrHandle;
        }
        if (const std::uintptr_t extHandle = extHandleForToplevel(live->second); extHandle != 0) {
          candidate.entry.captureHandle = extHandle;
        }
        candidate.toplevelOrder = live->second.order;
      }
      addCandidate(std::move(candidate), key);
    }

    for (const auto& [key, info] : liveToplevelByIdentity) {
      if (seenKeys.contains(key)) {
        continue;
      }
      if (membershipFilterApplied) {
        continue;
      }
      WindowSwitcherCandidate candidate;
      candidate.entry = makeEntryFromToplevel(platform, iconResolver, iconSize, info.appId, info);
      candidate.toplevelOrder = info.order;
      addCandidate(std::move(candidate), key);
    }

    std::ranges::stable_sort(candidates, [](const WindowSwitcherCandidate& a, const WindowSwitcherCandidate& b) {
      if (a.mruIndex != b.mruIndex) {
        return a.mruIndex < b.mruIndex;
      }
      if (a.workspaceKey != b.workspaceKey) {
        return a.workspaceKey < b.workspaceKey;
      }
      if (a.sortY != b.sortY) {
        return a.sortY < b.sortY;
      }
      if (a.sortX != b.sortX) {
        return a.sortX < b.sortX;
      }
      if (a.toplevelOrder != b.toplevelOrder) {
        return a.toplevelOrder < b.toplevelOrder;
      }
      const std::string titleA = !a.entry.title.empty() ? a.entry.title : a.entry.appId;
      const std::string titleB = !b.entry.title.empty() ? b.entry.title : b.entry.appId;
      return StringUtils::toLower(titleA) < StringUtils::toLower(titleB);
    });

    out.clear();
    out.reserve(candidates.size());

    if (!focusedKey.empty()) {
      for (auto it = candidates.begin(); it != candidates.end(); ++it) {
        const std::string key = identityKeyForEntry(it->entry);
        if (identityKeysEqual(key, focusedKey)) {
          out.push_back(std::move(it->entry));
          candidates.erase(it);
          break;
        }
      }
    }

    for (auto& candidate : candidates) {
      out.push_back(std::move(candidate.entry));
    }
  }

  [[nodiscard]] std::optional<WindowSwitcherScope> parseWindowSwitcherScope(std::string_view token) {
    if (token == "all") {
      return WindowSwitcherScope::All;
    }
    if (token == "output") {
      return WindowSwitcherScope::Output;
    }
    if (token == "workspace") {
      return WindowSwitcherScope::Workspace;
    }
    if (token == "current") {
      return WindowSwitcherScope::Current;
    }
    return std::nullopt;
  }

} // namespace

WindowSwitcher::WindowSwitcher() = default;

WindowSwitcher::~WindowSwitcher() {
  cancelShortcutModifierReleaseCheck();
  destroySurface();
}

struct WindowSwitcher::Instance {
  struct CardTransition {
    WindowSwitcherTile* tile = nullptr;
    float fromX = 0.0F;
    float fromY = 0.0F;
    float fromScaleX = 1.0F;
    float fromScaleY = 1.0F;
    float fromOpacity = 1.0F;
    float toX = 0.0F;
    float toY = 0.0F;
    float toScaleX = 1.0F;
    float toScaleY = 1.0F;
    float toOpacity = 1.0F;
    // Per second, as the step before this one left it.
    float speedX = 0.0F;
    float speedY = 0.0F;
    float speedScaleX = 0.0F;
    float speedScaleY = 0.0F;
    bool hideOnComplete = false;
    // The side a card enters on (-1 left, 1 right) when it goes from one end of a row to the other: it fades out where it
    // is, then in at its new place. 0: it travels.
    float wrapSide = 0.0F;
  };

  wl_output* output = nullptr;
  float uiLayoutScale = 1.0F;
  // The dim has its own surface under the switcher, so the cards' glass blurs the dimmed desktop.
  std::unique_ptr<Node> dimRoot;
  std::unique_ptr<LayerSurface> dimSurface;
  std::unique_ptr<LayerSurface> surface;
  GlassSurface glass; // after surface: destroyed first
  AnimationManager animations;
  std::unique_ptr<Node> sceneRoot;
  Signal<>::ScopedConnection glassConn;
  InputArea* input = nullptr;
  InputArea* panel = nullptr;
  Box* panelBackground = nullptr;
  Box* dimmer = nullptr;
  InputArea* strip = nullptr;
  std::vector<WindowSwitcherTile*> tiles;
  Label* counterLabel = nullptr;
  Box* countBackground = nullptr;
  Label* emptyLabel = nullptr;
  InputArea* captionArea = nullptr;
  WindowSwitcherCaption caption;
  InputDispatcher inputDispatcher;
  WindowSwitcherStyleLayout styleLayout;
  // One step of the carousel: every card is at lerp(from, to, progress) + speed * momentum. Both springs share one
  // config, so each card moves as if it had its own spring with its own speed.
  std::vector<CardTransition> carouselCards;
  float carouselProgress = 1.0F;
  float carouselMomentum = 0.0F;
  AnimationManager::Id carouselAnimId = 0;
  AnimationManager::Id carouselMomentumId = 0;
  bool contentSyncPending = false;
  bool pointerInside = false;
  bool revealStarted = false;
  bool glassDrawn = false;
  WindowSwitcherPlate tilePlate = WindowSwitcherPlate::Solid;
  float shownOpacity = 0.0F;
  float shownScale = Style::windowSwitcherRevealScale;
  AnimationManager::Id shownOpacityAnim = 0;
  AnimationManager::Id shownScaleAnim = 0;
  // Who moves the whole-surface opacity: the shell each frame, or one compositor animate (the Return).
  enum class OpacityDriver : std::uint8_t { Frames, Compositor };
  OpacityDriver opacityDriver = OpacityDriver::Frames;
  ShellConfig::WindowSwitcherStyle style = ShellConfig::WindowSwitcherStyle::Carousel;

  void placeCarousel() const {
    for (const CardTransition& card : carouselCards) {
      if (card.wrapSide != 0.0F) {
        placeWrapping(card);
        continue;
      }
      card.tile->setPosition(
          std::lerp(card.fromX, card.toX, carouselProgress) + card.speedX * carouselMomentum,
          std::lerp(card.fromY, card.toY, carouselProgress) + card.speedY * carouselMomentum
      );
      card.tile->setScale(
          std::lerp(card.fromScaleX, card.toScaleX, carouselProgress) + card.speedScaleX * carouselMomentum,
          std::lerp(card.fromScaleY, card.toScaleY, carouselProgress) + card.speedScaleY * carouselMomentum
      );
      card.tile->setOpacity(std::lerp(card.fromOpacity, card.toOpacity, carouselProgress));
    }
  }

  void placeWrapping(const CardTransition& card) const {
    const float progress = std::clamp(carouselProgress, 0.0F, 1.0F);
    const bool leaving = progress < 0.5F;
    const float part = leaving ? progress * 2.0F : progress * 2.0F - 1.0F;
    const float width = card.tile->width();
    if (leaving) {
      card.tile->setPosition(
          card.fromX - card.wrapSide * width * Style::windowSwitcherOutgoingCardSlide * part, card.fromY
      );
      card.tile->setScale(card.fromScaleX, card.fromScaleY);
      card.tile->setOpacity(std::lerp(card.fromOpacity, 0.0F, part));
    } else {
      card.tile->setPosition(
          card.toX + card.wrapSide * width * Style::windowSwitcherIncomingCardSlide * (1.0F - part), card.toY
      );
      card.tile->setScale(card.toScaleX, card.toScaleY);
      card.tile->setOpacity(std::lerp(0.0F, card.toOpacity, part));
    }
  }

  // Ends the step where it is; the cards keep their place, and the speed they had is in the result.
  std::vector<CardTransition> interruptCarousel() {
    const float rate = animations.velocity(carouselAnimId);
    const float momentumRate = animations.velocity(carouselMomentumId);
    animations.cancel(carouselAnimId);
    animations.cancel(carouselMomentumId);
    carouselAnimId = 0;
    carouselMomentumId = 0;
    std::vector<CardTransition> cards = std::exchange(carouselCards, {});
    for (CardTransition& card : cards) {
      if (card.wrapSide != 0.0F) {
        continue;
      }
      card.speedX = (card.toX - card.fromX) * rate + card.speedX * momentumRate;
      card.speedY = (card.toY - card.fromY) * rate + card.speedY * momentumRate;
      card.speedScaleX = (card.toScaleX - card.fromScaleX) * rate + card.speedScaleX * momentumRate;
      card.speedScaleY = (card.toScaleY - card.fromScaleY) * rate + card.speedScaleY * momentumRate;
    }
    return cards;
  }
};

void WindowSwitcher::initialize(
    ShellWaylandConnection& wayland, RenderContext* renderContext, CompositorPlatform& platform, ConfigService* config
) {
  m_wayland = &wayland;
  m_renderContext = renderContext;
  m_platform = &platform;
  m_config = config;
  m_thumbnailCapture = std::make_unique<ToplevelThumbnailCapture>(wayland);
}

void WindowSwitcher::registerIpc(IpcService& ipc) {
  ipc.bind(noctalia::cli::msg::windowSwitcher, [this](const std::string& args) -> std::string {
    const std::vector<std::string> words = noctalia::ipc::splitWords(args);
    std::string_view action;
    std::optional<WindowSwitcherScope> scope;
    for (const std::string& word : words) {
      if (std::ranges::contains(noctalia::cli::kMsgWindowSwitcherActionChoices, word)) {
        if (!action.empty()) {
          return "error: duplicate window-switcher action\n";
        }
        action = word;
      } else if (const auto parsed = parseWindowSwitcherScope(word); parsed.has_value()) {
        if (scope.has_value()) {
          return "error: duplicate window-switcher scope\n";
        }
        scope = parsed;
      } else {
        return "error: unknown window-switcher argument '" + word + "'\n";
      }
    }

    if (action == "close" || action == "hide") {
      if (isActive()) {
        beginClose();
      }
      return "ok\n";
    }
    // A swipe steps only the switcher it opened: after Esc or a click, the rest of the swipe does nothing.
    if (action == "next" || action == "prev") {
      if (isActive()) {
        cycleSelection(action == "next" ? 1 : -1);
      }
      return "ok\n";
    }
    if (action == "commit") {
      if (isActive()) {
        activateSelected();
      }
      // An empty switcher has nothing to activate.
      if (isActive()) {
        beginClose();
      }
      return "ok\n";
    }
    if (m_platform == nullptr) {
      return "error: compositor unavailable\n";
    }
    wl_output* output = m_platform->preferredInteractiveOutput();
    if (output == nullptr && m_wayland != nullptr && !m_wayland->outputs().empty()) {
      output = m_wayland->outputs().front().output;
    }
    if (output == nullptr) {
      return "error: no output available\n";
    }
    // A touchpad swipe opens it with no modifier held: the switcher stays open until commit or close.
    if (action == "open-next" || action == "open-prev") {
      if (!isActive()) {
        m_scopeOverride = scope.value_or(WindowSwitcherScope::None);
      }
      showWithDirection(output, action == "open-next" ? 1 : -1);
      return "ok\n";
    }
    m_scopeOverride = scope.value_or(WindowSwitcherScope::None);
    const bool wasActive = isActive();
    const std::uint32_t modifiers = isActive() && m_wayland != nullptr ? m_wayland->keyboardModifiers() : 0;
    showFromShortcut(output, modifiers);
    if (action == "hold" && !wasActive && isActive()) {
      m_shortcutState.expectHeldModifier();
    }
    return "ok\n";
  });
}

void WindowSwitcher::onConfigReload() {
  if (!isActive()) {
    return;
  }
  refreshWindows();
  if (m_instance != nullptr) {
    m_instance->styleLayout = {};
  }
  requestSceneUpdate();
}

void WindowSwitcher::onOutputChange() {
  if (!isActive()) {
    hide();
    m_windows.clear();
    m_selectedIndex = 0;
    return;
  }
  if (m_instance != nullptr && m_output != nullptr) {
    const auto* out = findOutput(*m_wayland, m_output);
    if (out == nullptr) {
      hide();
    }
  }
}

bool WindowSwitcher::mruEnabled() const { return m_config != nullptr && m_config->config().shell.windowSwitcher.mru; }

void WindowSwitcher::recordFocusedWindow() {
  if (m_platform == nullptr || !mruEnabled()) {
    return;
  }
  promoteMruKey(currentFocusedWindowKey(*m_platform));
}

void WindowSwitcher::promoteMruKey(const std::string& key) {
  if (key.empty() || m_platform == nullptr) {
    return;
  }

  const std::unordered_set<std::string> live = liveWindowKeys(*m_platform);
  std::erase_if(m_mruKeys, [&](const std::string& existing) { return existing != key && !live.contains(existing); });

  auto it = std::ranges::find(m_mruKeys, key);
  if (it == m_mruKeys.end()) {
    m_mruKeys.insert(m_mruKeys.begin(), key);
    return;
  }
  if (it != m_mruKeys.begin()) {
    std::rotate(m_mruKeys.begin(), it, it + 1);
  }
}

void WindowSwitcher::onToplevelChange() {
  if (!isActive()) {
    recordFocusedWindow();
    return;
  }
  const std::size_t previousCount = m_windows.size();
  refreshWindows();
  if (m_instance != nullptr && m_windows.size() != previousCount) {
    m_instance->styleLayout = {};
  } else if (m_instance != nullptr) {
    m_instance->contentSyncPending = true;
  }
  enqueueMissingThumbnailCaptures();
  requestSceneUpdate();
}

void WindowSwitcher::show(wl_output* output) { showWithDirection(output, 1); }

void WindowSwitcher::showFromShortcut(wl_output* output, std::uint32_t modifiers) {
  showWithDirection(output, (modifiers & KeyMod::Shift) != 0 ? -1 : 1);
  if (!setMode(Mode::Shortcut)) {
    return;
  }
  captureShortcutModifiers(modifiers);
}

void WindowSwitcher::showWithDirection(wl_output* output, int direction) {
  if (m_wayland == nullptr || m_renderContext == nullptr || m_platform == nullptr || output == nullptr) {
    return;
  }

  const bool wasActive = isActive();
  const bool outputChanged = output != m_output;
  if (!wasActive) {
    recordFocusedWindow();
    cancelShortcutModifierReleaseCheck();
    m_shortcutState.reset();
    m_shortcutSession.advance();
  }
  m_output = output;
  const std::string focusedKey = currentFocusedWindowKey(*m_platform);
  refreshWindows();

  if (wasActive) {
    cycleSelection(direction);
  } else {
    bool focusedListedFirst = false;
    if (!focusedKey.empty() && !m_windows.empty()) {
      const std::string frontKey = identityKeyForEntry(m_windows.front());
      focusedListedFirst = identityKeysEqual(frontKey, focusedKey);
    }
    m_selectedIndex = 0;
    if (m_windows.size() > 1 && focusedListedFirst) {
      m_selectedIndex = direction < 0 ? m_windows.size() - 1 : 1;
    }
  }
  if (!wasActive) {
    setMode(Mode::Pointer);
  }

  ensureSurface();
  if (m_instance == nullptr) {
    hide();
    return;
  }
  if (!wasActive && m_instance->revealStarted) {
    m_instance->surface->setKeyboardInteractivity(LayerShellKeyboard::Exclusive);
    m_instance->surface->setClickThrough(false);
    driveShown(true);
  }
  requestSceneUpdate();
  if (!wasActive || outputChanged) {
    startThumbnailCaptures();
  } else {
    enqueueMissingThumbnailCaptures();
  }
}

bool WindowSwitcher::setMode(Mode next) {
  const bool valid = windowSwitcherModeAllowed(m_mode, next);
  if (valid) {
    m_mode = next;
  }
  return valid;
}

// Return (P10): the chosen window is already activated; the surface takes no input and goes when the fade settles.
void WindowSwitcher::beginClose() {
  if (m_instance == nullptr || m_instance->surface == nullptr || !m_instance->revealStarted
      || !MotionService::instance().enabled()) {
    hide();
    return;
  }
  if (!setMode(Mode::Closing)) {
    return;
  }
  m_scopeOverride = WindowSwitcherScope::None;
  cancelShortcutModifierReleaseCheck();
  m_shortcutState.reset();
  m_shortcutSession.advance();
  cancelThumbnailCaptures();
  m_instance->pointerInside = false;
  m_instance->inputDispatcher.pointerLeave();
  m_instance->surface->setKeyboardInteractivity(LayerShellKeyboard::None);
  m_instance->surface->setClickThrough(true);
  driveShown(false);
}

// The compositor fades the whole surface, blur included; without it, the nodes fade and the blur stays.
void WindowSwitcher::applyShown(Instance& inst) {
  const bool compositorFades = inst.opacityDriver == Instance::OpacityDriver::Compositor
                               || inst.glass.setOpacity(inst.shownOpacity);
  const float nodeOpacity = compositorFades ? 1.0F : inst.shownOpacity;
  if (inst.panel != nullptr) {
    inst.panel->setOpacity(nodeOpacity);
    inst.panel->setScale(inst.shownScale);
  }
  DskSurfaceClient* dimDsk = inst.dimSurface != nullptr ? inst.dimSurface->dsk() : nullptr;
  if (dimDsk != nullptr && inst.opacityDriver == Instance::OpacityDriver::Frames) {
    dimDsk->set(DskSurfaceClient::Property::Opacity, {inst.shownOpacity, 0.0, 0.0, 0.0});
  }
  if (inst.dimmer != nullptr) {
    inst.dimmer->setOpacity(Style::windowSwitcherDimOpacity * (dimDsk != nullptr ? 1.0F : inst.shownOpacity));
  }
  if (inst.dimSurface != nullptr) {
    inst.dimSurface->requestRedraw();
  }
  if (inst.surface != nullptr) {
    inst.surface->requestRedraw();
  }
}

// Open: opacity and scale 0.95 -> 1 on fade. Return: opacity on fade_out, scale -> 0.96 on close; reduced motion keeps
// the scale. A reopen during the Return retargets both springs.
void WindowSwitcher::driveShown(bool shown) {
  Instance* inst = m_instance;
  if (inst == nullptr) {
    return;
  }
  // The Return fades in the compositor, so its blur fades with the content (layer_surface blur fade-out).
  inst->opacityDriver =
      !shown && inst->glass.animateOpacity(0.0, DskSurfaceClient::Curve::SpringEffectsFast)
          ? Instance::OpacityDriver::Compositor
          : Instance::OpacityDriver::Frames;
  if (DskSurfaceClient* dimDsk = inst->dimSurface != nullptr ? inst->dimSurface->dsk() : nullptr;
      dimDsk != nullptr && inst->opacityDriver == Instance::OpacityDriver::Compositor) {
    dimDsk->animate(
        DskSurfaceClient::Property::Opacity, DskSurfaceClient::Curve::SpringEffectsFast, {0.0, 0.0, 0.0, 0.0}
    );
  }
  auto apply = [inst] { applyShown(*inst); };
  if (shown || !MotionService::instance().reduced()) {
    inst->shownScaleAnim = inst->animations.drive(
        inst->shownScaleAnim, inst->shownScale, shown ? 1.0F : 0.96F,
        Style::spring(shown ? Tokens::springFade : Tokens::springClose),
        [inst, apply](float v) {
          inst->shownScale = v;
          apply();
        },
        [inst] { inst->shownScaleAnim = 0; }, nullptr, 0.0F, Unit::Scale, !shown
    );
  }
  inst->shownOpacityAnim = inst->animations.drive(
      inst->shownOpacityAnim, inst->shownOpacity, shown ? 1.0F : 0.0F,
      Style::spring(shown ? Tokens::springFade : Tokens::springFadeOut),
      [inst, apply](float v) {
        inst->shownOpacity = v;
        apply();
      },
      [this, inst] {
        inst->shownOpacityAnim = 0;
        // Never from inside the surface's own frame tick.
        DeferredCall::callLaterIfAlive(m_alive, [this, inst] {
          if (m_mode == Mode::Closing && m_instance == inst) {
            hide();
          }
        });
      }
  );
  apply();
}

void WindowSwitcher::captureShortcutModifiers(std::uint32_t modifiers) { m_shortcutState.capture(modifiers); }

void WindowSwitcher::hide() {
  if (m_mode == Mode::Hidden && m_instance == nullptr) {
    return;
  }

  setMode(Mode::Hidden);
  m_output = nullptr;
  m_windows.clear();
  m_selectedIndex = 0;
  m_scopeOverride = WindowSwitcherScope::None;
  cancelShortcutModifierReleaseCheck();
  m_shortcutState.reset();
  m_shortcutSession.advance();
  cancelThumbnailCaptures();
  destroySurface();
}

void WindowSwitcher::refreshWindows() {
  if (m_platform == nullptr) {
    m_windows.clear();
    return;
  }

  std::optional<std::string> selectedKey;
  std::unordered_map<std::string, std::shared_ptr<const ScreencopyImage>> thumbnails;
  thumbnails.reserve(m_windows.size());
  for (const auto& entry : m_windows) {
    if (entry.thumbnail != nullptr) {
      if (std::string key = identityKeyForEntry(entry); !key.empty()) {
        thumbnails.emplace(std::move(key), entry.thumbnail);
      }
    }
  }
  if (isActive() && m_selectedIndex < m_windows.size()) {
    selectedKey = identityKeyForEntry(m_windows[m_selectedIndex]);
    if (selectedKey->empty()) {
      selectedKey.reset();
    }
  }

  const int iconSize = static_cast<int>(std::round((Style::controlHeightLg + Style::spaceLg) * shellUiScale(m_config)));
  bool allOutputs = m_config == nullptr || m_config->config().shell.windowSwitcher.showAllOutputs;
  bool currentWorkspaceOnly = m_config != nullptr && m_config->config().shell.windowSwitcher.currentWorkspaceOnly;
  switch (m_scopeOverride) {
  case WindowSwitcherScope::All:
    allOutputs = true;
    currentWorkspaceOnly = false;
    break;
  case WindowSwitcherScope::Output:
    allOutputs = false;
    currentWorkspaceOnly = false;
    break;
  case WindowSwitcherScope::Workspace:
    allOutputs = true;
    currentWorkspaceOnly = true;
    break;
  case WindowSwitcherScope::Current:
    allOutputs = false;
    currentWorkspaceOnly = true;
    break;
  case WindowSwitcherScope::None:
    break;
  }
  buildWindowEntries(
      *m_platform, *m_wayland, m_iconResolver, iconSize, allOutputs ? nullptr : m_output, m_windows,
      currentFocusedWindowKey(*m_platform), mruEnabled() ? &m_mruKeys : nullptr, currentWorkspaceOnly
  );

  for (auto& entry : m_windows) {
    const auto thumbnail = thumbnails.find(identityKeyForEntry(entry));
    if (thumbnail != thumbnails.end()) {
      entry.thumbnail = thumbnail->second;
    }
  }

  if (selectedKey.has_value()) {
    for (std::size_t i = 0; i < m_windows.size(); ++i) {
      const std::string key = identityKeyForEntry(m_windows[i]);
      if (identityKeysEqual(key, *selectedKey)) {
        m_selectedIndex = i;
        return;
      }
    }
  }

  if (m_selectedIndex >= m_windows.size()) {
    m_selectedIndex = m_windows.empty() ? 0 : m_windows.size() - 1;
  }
}

void WindowSwitcher::startThumbnailCaptures() {
  cancelThumbnailCaptures();
  enqueueMissingThumbnailCaptures();
}

void WindowSwitcher::enqueueMissingThumbnailCaptures() {
  if (!isActive() || m_wayland == nullptr || m_thumbnailCapture == nullptr || !m_thumbnailCapture->available()) {
    return;
  }

  std::vector<bool> queued(m_windows.size(), false);
  auto enqueue = [this, &queued](std::size_t index) {
    if (index >= m_windows.size() || queued[index]) {
      return;
    }
    queued[index] = true;
    const WindowSwitcherEntry& entry = m_windows[index];
    const std::string key = identityKeyForEntry(entry);
    if (key.empty()
        || entry.captureHandle == 0
        || entry.thumbnail != nullptr
        || key == m_inFlightThumbnailKey
        || (entry.minimizeState.has_value() && entry.minimizeState->minimized)) {
      return;
    }
    const bool alreadyQueued = std::ranges::any_of(m_thumbnailQueue, [&key](const ThumbnailRequest& request) {
      return request.windowKey == key;
    });
    if (alreadyQueued) {
      return;
    }
    m_thumbnailQueue.push_back(ThumbnailRequest{.windowKey = key, .captureHandle = entry.captureHandle});
  };
  if (m_selectedIndex < m_windows.size()) {
    enqueue(m_selectedIndex);
    const std::size_t visibleCount = std::min(kVisibleCards, m_windows.size());
    const std::size_t centerSlot = visibleCount / 2;
    const std::size_t start = (m_selectedIndex + m_windows.size() - centerSlot) % m_windows.size();
    for (std::size_t slot = 0; slot < visibleCount; ++slot) {
      enqueue((start + slot) % m_windows.size());
    }
  }
  for (std::size_t i = 0; i < m_windows.size(); ++i) {
    enqueue(i);
  }
  captureNextThumbnail();
}

void WindowSwitcher::captureNextThumbnail() {
  if (!isActive() || m_wayland == nullptr || m_thumbnailCapture == nullptr || m_thumbnailCapture->busy()) {
    return;
  }

  while (!m_thumbnailQueue.empty()) {
    ThumbnailRequest request = std::move(m_thumbnailQueue.front());
    m_thumbnailQueue.pop_front();
    const auto foundWindow = std::ranges::find_if(m_windows, [&](const WindowSwitcherEntry& candidate) {
      return identityKeyForEntry(candidate) == request.windowKey;
    });
    if (foundWindow == m_windows.end()
        || (foundWindow->minimizeState.has_value() && foundWindow->minimizeState->minimized)) {
      continue;
    }
    auto* handle = reinterpret_cast<ext_foreign_toplevel_handle_v1*>(request.captureHandle);
    bool handleIsLive = false;
    m_wayland->visitExtToplevelHandles([&](ext_foreign_toplevel_handle_v1* live) { handleIsLive |= live == handle; });
    if (!handleIsLive) {
      continue;
    }

    m_inFlightThumbnailKey = request.windowKey;
    m_thumbnailCapture->capture(
        handle, 640, 400,
        [this, windowKey = std::move(request.windowKey)](std::optional<ScreencopyImage> image, std::string error) {
          if (!error.empty()) {
            kLog.debug("thumbnail capture skipped for {}: {}", windowKey, error);
          } else if (isActive() && image.has_value()) {
            auto thumbnail = std::make_shared<ScreencopyImage>(std::move(*image));
            for (auto& entry : m_windows) {
              if (identityKeyForEntry(entry) == windowKey) {
                entry.thumbnail = thumbnail;
              }
            }
            if (m_instance != nullptr) {
              m_instance->contentSyncPending = true;
            }
            requestSceneUpdate();
          }
          m_inFlightThumbnailKey.clear();
          captureNextThumbnail();
        }
    );
    return;
  }
}

void WindowSwitcher::cancelThumbnailCaptures() {
  m_thumbnailQueue.clear();
  m_inFlightThumbnailKey.clear();
  if (m_thumbnailCapture != nullptr) {
    m_thumbnailCapture->cancelInFlight();
  }
}

void WindowSwitcher::setSelectedIndex(std::size_t index) {
  if (m_windows.empty()) {
    m_selectedIndex = 0;
    return;
  }
  m_selectedIndex = index % m_windows.size();
  prioritizeSelectedThumbnail();
  syncSelection(true);
  requestSceneUpdate();
}

void WindowSwitcher::cycleSelection(int delta) {
  if (m_windows.empty()) {
    return;
  }
  const auto count = m_windows.size();
  const auto next = (static_cast<long>(m_selectedIndex) + delta) % static_cast<long>(count);
  m_selectedIndex =
      next >= 0 ? static_cast<std::size_t>(next) : static_cast<std::size_t>(next + static_cast<long>(count));
  prioritizeSelectedThumbnail();
  syncSelection(true);
  requestSceneUpdate();
}

void WindowSwitcher::navigateList(int delta) { cycleSelection(delta); }

void WindowSwitcher::prioritizeSelectedThumbnail() {
  if (m_selectedIndex >= m_windows.size() || m_windows[m_selectedIndex].thumbnail != nullptr) {
    return;
  }
  const std::string selectedKey = identityKeyForEntry(m_windows[m_selectedIndex]);
  const auto request = std::ranges::find_if(m_thumbnailQueue, [&](const ThumbnailRequest& queued) {
    return queued.windowKey == selectedKey;
  });
  if (request != m_thumbnailQueue.end()) {
    std::rotate(m_thumbnailQueue.begin(), request, request + 1);
  }
}

void WindowSwitcher::activateSelected() {
  if (m_platform == nullptr || m_windows.empty() || m_selectedIndex >= m_windows.size()) {
    return;
  }
  const WindowSwitcherEntry entry = m_windows[m_selectedIndex];
  if (mruEnabled()) {
    promoteMruKey(identityKeyForEntry(entry));
  }
  // Hyprland ignores zwlr_foreign_toplevel_handle_v1.activate while an exclusive
  // keyboard layer-shell surface is mapped (hyprwm/Hyprland#4829). Snapshot the
  // selection, drop the overlay's keyboard (Return), then activate on the next loop tick.
  CompositorPlatform* platform = m_platform;
  beginClose();
  DeferredCall::callLater([platform, entry] { activateWindowSwitcherEntry(*platform, entry); });
}

void WindowSwitcher::closeWindowAt(std::size_t index) {
  if (!isActive() || m_platform == nullptr || index >= m_windows.size()) {
    return;
  }
  const WindowSwitcherEntry& entry = m_windows[index];
  zwlr_foreign_toplevel_handle_v1* handle = nullptr;
  if (entry.closeHandle != 0) {
    handle = reinterpret_cast<zwlr_foreign_toplevel_handle_v1*>(entry.closeHandle);
    if (!m_platform->containsWlrToplevelHandle(handle)) {
      handle = nullptr;
    }
  }
  if (handle == nullptr && !entry.windowId.empty()) {
    handle = m_platform->toplevelHandleForCompositorWindowId(entry.windowId);
  }
  if (handle == nullptr) {
    const std::uintptr_t resolved = resolveCloseHandle(*m_platform, entry.windowId, entry.appId, entry.title);
    if (resolved != 0) {
      handle = reinterpret_cast<zwlr_foreign_toplevel_handle_v1*>(resolved);
      if (!m_platform->containsWlrToplevelHandle(handle)) {
        handle = nullptr;
      }
    }
  }
  // A window with no wlr handle closes through its compositor-issued ID.
  m_platform->closeToplevelInfo(
      ToplevelInfo{.identifier = entry.windowId, .handle = handle, .exactIdentity = !entry.windowId.empty()}
  );

  const std::size_t previousCount = m_windows.size();
  refreshWindows();
  if (m_windows.empty()) {
    beginClose();
    return;
  }
  if (m_selectedIndex >= m_windows.size()) {
    m_selectedIndex = m_windows.size() - 1;
  }
  if (m_instance != nullptr) {
    if (m_windows.size() != previousCount) {
      m_instance->styleLayout = {};
    } else {
      m_instance->contentSyncPending = true;
    }
  }
  requestSceneUpdate();
}

void WindowSwitcher::requestSceneUpdate() {
  if (m_instance != nullptr && m_instance->surface != nullptr) {
    m_instance->surface->requestLayout();
    m_instance->surface->requestRedraw();
  }
}

void WindowSwitcher::syncSelection(bool animate) {
  if (m_instance == nullptr || m_instance->strip == nullptr || m_instance->surface == nullptr) {
    return;
  }
  if (m_instance->tiles.size() != m_windows.size()) {
    m_instance->styleLayout = {};
    m_instance->contentSyncPending = true;
    return;
  }

  using CardTransition = Instance::CardTransition;
  const std::vector<WindowSwitcherCardTarget> previousTargets = m_instance->styleLayout.cards;
  const bool interrupted = m_instance->carouselAnimId != 0;
  const std::vector<CardTransition> moving = m_instance->interruptCarousel();
  // `scale`: the tile's width and height at that speed, over the ones it has now.
  const auto keepSpeed = [&moving](CardTransition& card, float scaleW, float scaleH) {
    const auto was = std::ranges::find(moving, card.tile, &CardTransition::tile);
    if (was != moving.end()) {
      card.speedX = was->speedX;
      card.speedY = was->speedY;
      card.speedScaleX = was->speedScaleX * scaleW;
      card.speedScaleY = was->speedScaleY * scaleH;
    }
  };

  const ShellConfig::WindowSwitcherConfig switcherConfig =
      m_config != nullptr ? m_config->config().shell.windowSwitcher : ShellConfig::WindowSwitcherConfig{};
  if (m_instance->surface->width() > 0 && m_instance->surface->height() > 0) {
    m_instance->styleLayout = computeSwitcherLayout(
        static_cast<float>(m_instance->surface->width()), static_cast<float>(m_instance->surface->height()),
        m_instance->uiLayoutScale, m_windows.size(), m_selectedIndex, switcherConfig
    );
    if (m_instance->caption.plate() != nullptr) {
      const WindowSwitcherStyleLayout& layout = m_instance->styleLayout;
      const bool shown = layout.captionWidth > 0.0F && m_selectedIndex < m_windows.size();
      m_instance->caption.setVisible(shown);
      if (shown) {
        m_instance->caption.setEntry(m_windows[m_selectedIndex]);
        m_instance->caption.place(
            m_instance->surface->renderTarget().renderer(), 0.0F, 0.0F, layout.captionWidth, layout.captionHeight
        );
      }
    }
    positionPanel(
        *m_instance, static_cast<float>(m_instance->surface->width()), static_cast<float>(m_instance->surface->height())
    );
  }

  Renderer& renderer = m_instance->surface->renderTarget().renderer();
  const std::vector<WindowSwitcherCardTarget>& targets = m_instance->styleLayout.cards;

  // The way the row moves: the newly selected card always goes to the middle. In a row, a card that goes the other way
  // wraps round.
  float rowTravel = 0.0F;
  if (animate && m_instance->styleLayout.boxed && m_selectedIndex < m_instance->tiles.size()) {
    const WindowSwitcherTile* selected = m_instance->tiles[m_selectedIndex];
    if (selected != nullptr && selected->visible()) {
      rowTravel = targets[m_selectedIndex].x - selected->x();
    }
  }

  std::vector<CardTransition> transitions;
  transitions.reserve(m_instance->tiles.size());
  for (std::size_t windowIndex = 0; windowIndex < m_instance->tiles.size(); ++windowIndex) {
    WindowSwitcherTile* tile = m_instance->tiles[windowIndex];
    if (tile == nullptr) {
      continue;
    }

    const bool wasVisible = tile->visible();
    const float oldW = tile->width();
    const float oldH = tile->height();
    const float oldVisualW = oldW * tile->scaleX();
    const float oldVisualH = oldH * tile->scaleY();
    const float oldVisualX = tile->x() + (tile->width() - oldVisualW) * 0.5F;
    const float oldVisualY = tile->y() + (tile->height() - oldVisualH) * 0.5F;
    const float oldOpacity = tile->opacity();
    const WindowSwitcherCardTarget& target = targets[windowIndex];
    const bool wasTargetVisible = windowIndex < previousTargets.size() && previousTargets[windowIndex].visible;

    if (target.visible) {
      tile->bind(
          renderer, m_windows[windowIndex], target.depth, target.showCaption, target.iconPlacement, target.closePlacement
      );
      tile->setCardSize(target.width, target.height);
      tile->setZIndex(target.zIndex);
      tile->setVisible(true);

      if (!animate) {
        tile->setPosition(target.x, target.y);
        tile->setScale(1.0F);
        tile->setOpacity(target.opacity);
        continue;
      }

      float startVisualW = oldVisualW;
      float startVisualH = oldVisualH;
      float startVisualX = oldVisualX;
      float startVisualY = oldVisualY;
      float startOpacity = oldOpacity;
      if (!wasVisible) {
        startVisualW = target.width * Style::windowSwitcherIncomingCardScale;
        startVisualH = target.height * Style::windowSwitcherIncomingCardScale;
        startVisualX = target.x + target.direction * target.width * Style::windowSwitcherIncomingCardSlide;
        startVisualY = target.y + (target.height - startVisualH) * 0.5F;
        startOpacity = 0.0F;
      } else if (interrupted && wasTargetVisible) {
        // A card that entered during the cancelled step now occupies a stable
        // slot and must not remain transparent through successive repeats.
        startOpacity = target.opacity;
      }

      CardTransition transition;
      transition.tile = tile;
      transition.fromScaleX = target.width > 0.0F ? startVisualW / target.width : 1.0F;
      transition.fromScaleY = target.height > 0.0F ? startVisualH / target.height : 1.0F;
      transition.fromX = startVisualX - (target.width - startVisualW) * 0.5F;
      transition.fromY = startVisualY - (target.height - startVisualH) * 0.5F;
      transition.fromOpacity = startOpacity;
      transition.toX = target.x;
      transition.toY = target.y;
      transition.toOpacity = target.opacity;
      const float travel = transition.toX - transition.fromX;
      if (wasVisible && std::abs(rowTravel) >= 1.0F && std::abs(travel) >= 1.0F && travel * rowTravel < 0.0F) {
        transition.wrapSide = travel > 0.0F ? 1.0F : -1.0F;
        transition.fromOpacity = oldOpacity;
      } else if (wasVisible) {
        keepSpeed(transition, oldW / std::max(1.0F, target.width), oldH / std::max(1.0F, target.height));
      }
      transitions.push_back(transition);
      continue;
    }

    if (!wasVisible || !animate || (interrupted && !wasTargetVisible)) {
      tile->setVisible(false);
      tile->setScale(1.0F);
      continue;
    }

    const float direction = oldVisualX + oldVisualW * 0.5F < m_instance->styleLayout.stripWidth * 0.5F ? -1.0F : 1.0F;
    const float targetVisualW = oldVisualW * Style::windowSwitcherIncomingCardScale;
    const float targetVisualH = oldVisualH * Style::windowSwitcherIncomingCardScale;
    const float targetVisualX = oldVisualX + direction * oldVisualW * Style::windowSwitcherOutgoingCardSlide;
    const float targetVisualY = oldVisualY + (oldVisualH - targetVisualH) * 0.5F;
    tile->setZIndex(0);

    CardTransition transition;
    transition.tile = tile;
    transition.fromX = tile->x();
    transition.fromY = tile->y();
    transition.fromScaleX = tile->scaleX();
    transition.fromScaleY = tile->scaleY();
    transition.fromOpacity = oldOpacity;
    transition.toScaleX = tile->width() > 0.0F ? targetVisualW / tile->width() : 1.0F;
    transition.toScaleY = tile->height() > 0.0F ? targetVisualH / tile->height() : 1.0F;
    transition.toX = targetVisualX - (tile->width() - targetVisualW) * 0.5F;
    transition.toY = targetVisualY - (tile->height() - targetVisualH) * 0.5F;
    transition.toOpacity = 0.0F;
    transition.hideOnComplete = true;
    keepSpeed(transition, 1.0F, 1.0F);
    transitions.push_back(transition);
  }

  m_instance->contentSyncPending = false;
  if (m_instance->emptyLabel != nullptr) {
    m_instance->emptyLabel->setVisible(m_windows.empty());
  }
  if (m_instance->counterLabel != nullptr) {
    if (m_windows.empty()) {
      m_instance->counterLabel->setText(i18n::trp("window-switcher.count", 0));
    } else {
      m_instance->counterLabel->setText(std::to_string(m_selectedIndex + 1) + " / " + std::to_string(m_windows.size()));
    }
  }

  if (!animate || transitions.empty()) {
    return;
  }

  float topSpeed = 0.0F;
  for (const CardTransition& card : transitions) {
    topSpeed = std::max({topSpeed, std::abs(card.speedX), std::abs(card.speedY)});
  }

  Instance* instance = m_instance;
  InputArea* animationOwner = instance->strip;
  instance->carouselCards = std::move(transitions);
  instance->carouselProgress = 0.0F;
  instance->carouselMomentum = 0.0F;
  instance->placeCarousel();
  if (topSpeed >= 1.0F) {
    Threshold halfPixel = Threshold::px(std::max(100.0F, topSpeed));
    halfPixel.clamp01 = false;
    instance->carouselMomentumId = instance->animations.animateSpring(
        0.0F, 0.0F, Style::spring(Tokens::springMove),
        [instance](float momentum) {
          instance->carouselMomentum = momentum;
          instance->placeCarousel();
        },
        [instance] { instance->carouselMomentumId = 0; }, animationOwner, 1.0F, halfPixel
    );
  }
  instance->carouselAnimId = instance->animations.animateSpring(
      0.0F, 1.0F, Style::spring(Tokens::springMove),
      [instance](float progress) {
        instance->carouselProgress = progress;
        instance->placeCarousel();
        if (instance->pointerInside) {
          instance->inputDispatcher.syncPointerHover();
        }
      },
      [this, instance] {
        if (m_instance != instance) {
          return;
        }
        for (const CardTransition& transition : instance->interruptCarousel()) {
          transition.tile->setPosition(transition.toX, transition.toY);
          transition.tile->setScale(transition.toScaleX, transition.toScaleY);
          if (transition.hideOnComplete) {
            transition.tile->setVisible(false);
            transition.tile->setScale(1.0F);
          }
        }
        if (instance->pointerInside) {
          instance->inputDispatcher.syncPointerHover();
        }
        if (instance->contentSyncPending) {
          requestSceneUpdate();
        }
      },
      animationOwner
  , 0.0F, Unit::Progress);
}

bool WindowSwitcher::matchesTrigger(const KeyboardEvent& event) const noexcept {
  if (!event.pressed || event.preedit) {
    return false;
  }
  if (m_config == nullptr) {
    return false;
  }
  const std::uint32_t shortcutModifiers = event.modifiers & WindowSwitcherShortcutState::kModifierMask;
  if (shortcutModifiers == 0) {
    return false;
  }

  const std::uint32_t normalizedModifiers = event.modifiers & ~shortcutModifiers;
  return m_config->matchesKeybind(KeybindAction::TabNext, event.sym, normalizedModifiers)
      || m_config->matchesKeybind(KeybindAction::TabPrevious, event.sym, normalizedModifiers);
}

bool WindowSwitcher::isModifierRelease(const KeyboardEvent& event) const noexcept {
  return !event.pressed && (KeySymbol::modifierMask(event.sym) & m_shortcutState.modifiers()) != 0;
}

void WindowSwitcher::onKeyboardModifiers(std::uint32_t modifiers) {
  if (m_mode != Mode::Shortcut) {
    return;
  }
  if (!m_shortcutState.hasPendingRelease()) {
    const bool focused = m_instance != nullptr
        && m_instance->surface != nullptr
        && m_wayland->lastKeyboardSurface() == m_instance->surface->wlSurface();
    if (!m_shortcutState.hasPendingFocusCheck() || !focused) {
      return;
    }
  }
  m_shortcutState.updateModifiers(modifiers);
  scheduleShortcutModifierReleaseCheck();
}

void WindowSwitcher::scheduleShortcutModifierReleaseCheck() {
  if (!m_shortcutState.beginReleaseCheck()) {
    return;
  }

  // Keep an input method's mirrored release and the following physical mask
  // restoration ahead of the decision, even when the socket read is split.
  if (m_wayland != nullptr && m_wayland->display() != nullptr) {
    m_shortcutReleaseSync = wl_display_sync(m_wayland->display());
    if (m_shortcutReleaseSync != nullptr) {
      static constexpr wl_callback_listener kReleaseSyncListener = {
          .done = &WindowSwitcher::handleShortcutModifierReleaseSync,
      };
      if (wl_callback_add_listener(m_shortcutReleaseSync, &kReleaseSyncListener, this) == 0) {
        return;
      }
      wl_callback_destroy(m_shortcutReleaseSync);
      m_shortcutReleaseSync = nullptr;
    }
  }

  const LatestRequest::Ticket ticket = m_shortcutSession.ticket();
  DeferredCall::callLaterIfAlive(m_alive, [this, ticket] {
    if (!m_shortcutSession.current(ticket)) {
      return;
    }
    completeShortcutModifierReleaseCheck();
  });
}

void WindowSwitcher::completeShortcutModifierReleaseCheck() {
  if (m_mode != Mode::Shortcut || m_wayland == nullptr) {
    return;
  }
  if (!m_shortcutState.completeReleaseCheck(m_wayland->keyboardModifiers())) {
    return;
  }
  activateSelected();
  beginClose();
}

void WindowSwitcher::cancelShortcutModifierReleaseCheck() {
  if (m_shortcutReleaseSync == nullptr) {
    return;
  }
  wl_callback_destroy(m_shortcutReleaseSync);
  m_shortcutReleaseSync = nullptr;
}

void WindowSwitcher::handleShortcutModifierReleaseSync(
    void* data, wl_callback* callback, std::uint32_t /*callbackData*/
) {
  auto* self = static_cast<WindowSwitcher*>(data);
  if (self->m_shortcutReleaseSync != callback) {
    return;
  }
  self->m_shortcutReleaseSync = nullptr;
  wl_callback_destroy(callback);
  self->completeShortcutModifierReleaseCheck();
}

bool WindowSwitcher::onKeyboardEvent(const KeyboardEvent& event) {
  if (isActive() && m_instance == nullptr) {
    hide();
    return false;
  }

  if (!isActive()) {
    if (matchesTrigger(event)) {
      if (m_platform == nullptr) {
        return false;
      }
      wl_output* output = m_platform->preferredInteractiveOutput();
      if (output == nullptr && m_wayland != nullptr && !m_wayland->outputs().empty()) {
        output = m_wayland->outputs().front().output;
      }
      if (output == nullptr) {
        return false;
      }
      showFromShortcut(output, event.modifiers);
      return true;
    }
    return false;
  }

  if (m_mode == Mode::Shortcut) {
    captureShortcutModifiers(event.modifiers);
    if (!event.pressed) {
      captureShortcutModifiers(KeySymbol::modifierMask(event.sym));
    }
  }

  if (isModifierRelease(event)) {
    if (m_shortcutState.noteRelease(KeySymbol::modifierMask(event.sym), event.modifiers)) {
      scheduleShortcutModifierReleaseCheck();
    }
    return true;
  }

  if (!event.pressed || event.preedit) {
    return true;
  }

  const std::uint32_t normalizedModifiers = event.modifiers & ~m_shortcutState.modifiers();
  auto matchesAction = [&](KeybindAction action) {
    if (m_config != nullptr) {
      return m_config->matchesKeybind(action, event.sym, normalizedModifiers);
    }
    return KeybindMatcher::matches(action, event.sym, normalizedModifiers);
  };

  if (matchesAction(KeybindAction::Cancel)) {
    beginClose();
    return true;
  }

  if (matchesAction(KeybindAction::TabPrevious)) {
    cycleSelection(-1);
    return true;
  }

  if (matchesAction(KeybindAction::TabNext)) {
    cycleSelection(1);
    return true;
  }

  if (matchesAction(KeybindAction::Validate)) {
    activateSelected();
    beginClose();
    return true;
  }

  if (matchesAction(KeybindAction::Left)) {
    navigateList(-1);
    return true;
  }
  if (matchesAction(KeybindAction::Right)) {
    navigateList(1);
    return true;
  }
  if (matchesAction(KeybindAction::Up)) {
    navigateList(-1);
    return true;
  }
  if (matchesAction(KeybindAction::Down)) {
    navigateList(1);
    return true;
  }

  return true;
}

bool WindowSwitcher::ownsSurface(const wl_surface* surface) const noexcept {
  return surface != nullptr && m_instance != nullptr && m_instance->surface != nullptr && m_instance->surface->wlSurface() == surface;
}

bool WindowSwitcher::onPointerEvent(const PointerEvent& event) {
  if (!isActive() || m_instance == nullptr || m_instance->surface == nullptr) {
    return false;
  }

  Instance* target = m_instance;
  const bool onTarget =
      event.surface != nullptr && target->surface != nullptr && event.surface == target->surface.get();

  switch (event.type) {
  case PointerEvent::Type::Enter:
    if (onTarget) {
      target->pointerInside = true;
      target->inputDispatcher.pointerEnter(static_cast<float>(event.sx), static_cast<float>(event.sy), event.serial);
    }
    return onTarget;
  case PointerEvent::Type::Leave:
    if (onTarget || target->pointerInside) {
      target->pointerInside = false;
      target->inputDispatcher.pointerLeave();
    }
    return onTarget || target->pointerInside;
  case PointerEvent::Type::Motion:
    if (onTarget) {
      target->pointerInside = true;
    }
    if (onTarget || target->pointerInside) {
      target->inputDispatcher.pointerMotion(static_cast<float>(event.sx), static_cast<float>(event.sy), 0);
      return true;
    }
    return false;
  case PointerEvent::Type::Button: {
    const bool pressed = event.pressed;
    if (onTarget) {
      target->pointerInside = true;
    }
    if (!onTarget && !target->pointerInside) {
      if (pressed) {
        beginClose();
        return true;
      }
      return false;
    }
    if (pressed
        && onTarget
        && (target->inputDispatcher.hoveredArea() == nullptr
            || target->inputDispatcher.hoveredArea() == target->input)) {
      beginClose();
      return true;
    }
    return target->inputDispatcher.pointerButton(
        static_cast<float>(event.sx), static_cast<float>(event.sy), event.button, pressed, event.serial, event.time,
        event.touch
    );
  }
  case PointerEvent::Type::Axis:
    if (onTarget || target->pointerInside) {
      return target->inputDispatcher.pointerAxis(
          static_cast<float>(event.sx), static_cast<float>(event.sy), event.axis, event.axisSource, event.axisValue,
          event.axisDiscrete, event.axisValue120, event.axisLines
      );
    }
    return false;
  }

  return false;
}

void WindowSwitcher::ensureSurface() {
  if (m_wayland == nullptr || m_renderContext == nullptr || m_output == nullptr) {
    return;
  }
  const auto* output = findOutput(*m_wayland, m_output);
  if (output == nullptr || !output->hasUsableGeometry()) {
    return;
  }

  if (m_instance != nullptr && m_instance->output == m_output && m_instance->surface != nullptr) {
    return;
  }

  destroySurface();

  auto inst = std::make_unique<Instance>();
  inst->output = m_output;
  inst->uiLayoutScale = shellUiScale(m_config);

  auto config = LayerSurfaceConfig{
      .nameSpace = "andromeda-window-switcher",
      .layer = LayerShellLayer::Overlay,
      .anchor = LayerShellAnchor::Top | LayerShellAnchor::Bottom | LayerShellAnchor::Left | LayerShellAnchor::Right,
      .width = 0,
      .height = 0,
      .exclusiveZone = -1,
      .keyboard = LayerShellKeyboard::Exclusive,
      .defaultWidth = static_cast<std::uint32_t>(output->effectiveLogicalWidth()),
      .defaultHeight = static_cast<std::uint32_t>(output->effectiveLogicalHeight()),
  };
  const auto screenWidth = static_cast<float>(output->effectiveLogicalWidth());
  const auto screenHeight = static_cast<float>(output->effectiveLogicalHeight());
  const WindowSwitcherStyleLayout layout = computeSwitcherLayout(
      screenWidth, screenHeight, inst->uiLayoutScale, m_windows.size(), m_selectedIndex,
      m_config != nullptr ? m_config->config().shell.windowSwitcher : ShellConfig::WindowSwitcherConfig{}
  );
  // positionPanel centres it.
  config.opening = OpeningGlass{
      .role = glass::Role::Panel,
      .rect = {static_cast<int>((screenWidth - layout.panelWidth) * 0.5F),
               static_cast<int>((screenHeight - layout.panelHeight) * 0.5F), static_cast<int>(layout.panelWidth),
               static_cast<int>(layout.panelHeight)},
  };

  auto* instPtr = inst.get();

  // Made first: the compositor stacks layer surfaces in creation order, so the dim stays under the switcher.
  inst->dimSurface = std::make_unique<LayerSurface>(
      *m_wayland,
      LayerSurfaceConfig{
          .nameSpace = "andromeda-window-switcher-dim",
          .layer = LayerShellLayer::Overlay,
          .anchor = config.anchor,
          .width = 0,
          .height = 0,
          .exclusiveZone = -1,
          .keyboard = LayerShellKeyboard::None,
          .defaultWidth = config.defaultWidth,
          .defaultHeight = config.defaultHeight,
      }
  );
  inst->dimSurface->setRenderContext(m_renderContext);
  inst->dimSurface->setConfigureCallback([instPtr](std::uint32_t /*width*/, std::uint32_t /*height*/) {
    instPtr->dimSurface->requestLayout();
  });
  inst->dimSurface->setPrepareFrameCallback([this, instPtr](bool /*needsUpdate*/, bool /*needsLayout*/) {
    LayerSurface& dim = *instPtr->dimSurface;
    const auto w = static_cast<float>(dim.width());
    const auto h = static_cast<float>(dim.height());
    if (w <= 0.0F || h <= 0.0F || m_renderContext == nullptr) {
      return;
    }
    m_renderContext->makeCurrent(dim.renderTarget());
    if (instPtr->dimRoot == nullptr) {
      instPtr->dimRoot = ui::node({});
      instPtr->dimRoot->addChild(ui::box({
          .out = &instPtr->dimmer,
          .fill = colorSpecFromRole(ColorRole::Shadow),
          .participatesInLayout = false,
      }));
      dim.setSceneRoot(instPtr->dimRoot.get());
      applyShown(*instPtr);
    }
    instPtr->dimRoot->setSize(w, h);
    instPtr->dimmer->setFrameSize(w, h);
  });

  inst->surface = std::make_unique<LayerSurface>(*m_wayland, std::move(config));
  inst->surface->setRenderContext(m_renderContext);
  inst->surface->setAnimationManager(&inst->animations);

  inst->surface->setConfigureCallback([instPtr](std::uint32_t /*width*/, std::uint32_t /*height*/) {
    if (instPtr->surface != nullptr) {
      instPtr->surface->requestLayout();
    }
  });
  inst->surface->setPrepareFrameCallback([this, instPtr](bool needsUpdate, bool needsLayout) {
    if (!isActive() || m_instance != instPtr) {
      return;
    }
    prepareFrame(*instPtr, needsUpdate, needsLayout);
  });
  // Also while Closing: the blur region follows the Return's scale.
  inst->surface->setFrameTickCallback([this, instPtr](float /*deltaMs*/) {
    if (m_mode == Mode::Hidden || m_instance != instPtr || instPtr->surface == nullptr) {
      return;
    }
    positionPanel(
        *instPtr, static_cast<float>(instPtr->surface->width()), static_cast<float>(instPtr->surface->height())
    );
  });
  inst->surface->setClosedCallback([this] { hide(); });

  if (!inst->dimSurface->initialize(m_output)) {
    kLog.warn("failed to initialize window switcher dim");
    return;
  }
  inst->dimSurface->setClickThrough(true);
  inst->dimSurface->setInputRegion({});
  if (!inst->surface->initialize(m_output)) {
    kLog.warn("failed to initialize window switcher overlay");
    return;
  }

  m_instance = inst.release();
}

void WindowSwitcher::destroySurface() {
  if (m_instance == nullptr) {
    return;
  }

  m_instance->inputDispatcher.setSceneRoot(nullptr);
  m_instance->animations.cancelAll();
  if (m_instance->surface != nullptr) {
    m_instance->surface->setClosedCallback(nullptr);
    m_instance->surface->setPrepareFrameCallback(nullptr);
    m_instance->surface->setFrameTickCallback(nullptr);
    m_instance->surface->setConfigureCallback(nullptr);
    m_instance->surface->setSceneRoot(nullptr);
  }
  if (m_instance->dimSurface != nullptr) {
    m_instance->dimSurface->setPrepareFrameCallback(nullptr);
    m_instance->dimSurface->setConfigureCallback(nullptr);
    m_instance->dimSurface->setSceneRoot(nullptr);
  }
  delete m_instance;
  m_instance = nullptr;
}

void WindowSwitcher::prepareFrame(Instance& instance, bool /*needsUpdate*/, bool /*needsLayout*/) {
  if (!isActive() || m_renderContext == nullptr || instance.surface == nullptr) {
    return;
  }

  const auto width = instance.surface->width();
  const auto height = instance.surface->height();
  if (width == 0 || height == 0) {
    return;
  }

  m_renderContext->makeCurrent(instance.surface->renderTarget());
  Renderer& renderer = instance.surface->renderTarget().renderer();

  const ShellConfig::WindowSwitcherConfig switcherConfig =
      m_config != nullptr ? m_config->config().shell.windowSwitcher : ShellConfig::WindowSwitcherConfig{};
  const auto layout = computeSwitcherLayout(
      static_cast<float>(width), static_cast<float>(height), instance.uiLayoutScale, m_windows.size(), m_selectedIndex,
      switcherConfig
  );
  const bool needsSceneBuild = instance.sceneRoot == nullptr
      || static_cast<std::uint32_t>(std::round(instance.sceneRoot->width())) != width
      || static_cast<std::uint32_t>(std::round(instance.sceneRoot->height())) != height
      || instance.tiles.size() != m_windows.size()
      || instance.style != switcherConfig.style;
  if (needsSceneBuild) {
    instance.styleLayout = layout;
    buildScene(instance, width, height);
  } else {
    const bool layoutChanged = !instance.styleLayout.sameGeometryAs(layout);
    instance.styleLayout = layout;
    if ((instance.contentSyncPending || layoutChanged) && instance.carouselAnimId == 0) {
      syncSelection(layoutChanged);
    }
    if (instance.sceneRoot != nullptr && instance.sceneRoot->layoutDirty()) {
      instance.sceneRoot->layout(renderer);
    }
    positionPanel(instance, static_cast<float>(width), static_cast<float>(height));
  }
  if (instance.pointerInside) {
    instance.inputDispatcher.syncPointerHover();
  }
}

void WindowSwitcher::positionPanel(Instance& instance, float screenW, float screenH) {
  if (instance.panel == nullptr || instance.strip == nullptr) {
    return;
  }
  const WindowSwitcherStyleLayout& layout = instance.styleLayout;
  const float panelX = std::round((screenW - layout.panelWidth) * 0.5F);
  const float panelY = std::round((screenH - layout.panelHeight) * 0.5F);
  instance.panel->setPosition(panelX, panelY);
  instance.panel->setFrameSize(layout.panelWidth, layout.panelHeight);
  if (instance.panelBackground != nullptr) {
    instance.panelBackground->setVisible(layout.boxed);
    instance.panelBackground->setPosition(0.0F, 0.0F);
    instance.panelBackground->setFrameSize(layout.panelWidth, layout.panelHeight);
  }
  instance.strip->setPosition(layout.stripX, layout.stripY);
  instance.strip->setFrameSize(layout.stripWidth, layout.stripHeight);
  if (instance.countBackground != nullptr) {
    instance.countBackground->setPosition(layout.countX, layout.countY);
    instance.countBackground->setFrameSize(layout.countWidth, layout.countHeight);
  }
  if (instance.counterLabel != nullptr) {
    instance.counterLabel->setPosition(
        (layout.countWidth - instance.counterLabel->width()) * 0.5F,
        (layout.countHeight - instance.counterLabel->height()) * 0.5F
    );
  }
  if (instance.captionArea != nullptr) {
    instance.captionArea->setPosition(layout.captionX, layout.captionY);
    instance.captionArea->setFrameSize(layout.captionWidth, layout.captionHeight);
  }
  if (instance.emptyLabel != nullptr) {
    instance.emptyLabel->setPosition(
        layout.stripX + (layout.stripWidth - instance.emptyLabel->width()) * 0.5F,
        layout.stripY + (layout.stripHeight - instance.emptyLabel->height()) * 0.5F
    );
  }

  const glass::Material material = Style::islandGlass();
  std::vector<GlassCard> cards;
  const auto card = [&cards, &material, &instance](Node& node, float radius) {
    float left = 0.0F, top = 0.0F, right = 0.0F, bottom = 0.0F;
    Node::transformedBounds(&node, left, top, right, bottom);
    const float width = right - left;
    const float height = bottom - top;
    if (width <= 0.0F || height <= 0.0F || node.width() <= 0.0F || node.height() <= 0.0F) {
      return;
    }
    const float cornerScale = std::min(width / node.width(), height / node.height());
    cards.push_back(GlassCard{
        .rect = {left, top, width, height},
        .radius = radius * cornerScale,
        .material = material,
        .node = &node,
        .role = glass::Role::Panel,
        .inkRoot = cards.empty() ? instance.sceneRoot.get() : nullptr,
    });
  };
  const float tileRadius = Style::scaledRadiusXl(instance.uiLayoutScale);
  if (layout.boxed && instance.panelBackground != nullptr) {
    card(*instance.panelBackground, tileRadius);
  }
  // Every card keeps its own rounded glass, back to front; the compositor hides the covered part. Tiles in a glass box
  // are fills on it.
  const bool tileFills = layout.boxed;
  std::vector<WindowSwitcherTile*> visible;
  visible.reserve(instance.tiles.size());
  for (WindowSwitcherTile* tile : instance.tiles) {
    if (!tileFills && tile != nullptr && tile->visible() && tile->opacity() > kVisibleOpacityThreshold) {
      visible.push_back(tile);
    }
  }
  std::ranges::stable_sort(visible, {}, [](const WindowSwitcherTile* tile) { return tile->zIndex(); });
  for (WindowSwitcherTile* tile : visible) {
    if (tile->frame()->visible()) {
      card(*tile->frame(), tileRadius);
    }
  }
  if (instance.caption.plate() != nullptr && instance.caption.plate()->visible()) {
    card(*instance.caption.plate(), tileRadius);
  }
  if (!tileFills && instance.countBackground != nullptr) {
    card(*instance.countBackground, Style::scaledRadiusMd(instance.uiLayoutScale));
  }
  const bool glassDrawn = instance.surface->setGlassCards(cards);
  instance.glass.apply(*instance.surface, GlassSurface::Kind::Shape);
  if (glassDrawn != instance.glassDrawn) {
    instance.glassDrawn = glassDrawn;
    const ColorSpec plate = glassDrawn ? clearColorSpec() : colorSpecFromRole(ColorRole::SolidRegular);
    if (instance.panelBackground != nullptr) {
      instance.panelBackground->setFill(plate);
    }
  }
  instance.tilePlate = tileFills ? WindowSwitcherPlate::Fill
      : glassDrawn               ? WindowSwitcherPlate::Glass
                                 : WindowSwitcherPlate::Solid;
  if (instance.countBackground != nullptr) {
    instance.countBackground->setFill(windowSwitcherPlateColor(instance.tilePlate));
  }
  if (instance.caption.plate() != nullptr) {
    instance.caption.setFill(windowSwitcherPlateColor(instance.tilePlate));
  }
  for (WindowSwitcherTile* tile : instance.tiles) {
    tile->setPlate(instance.tilePlate);
  }
}

void WindowSwitcher::buildScene(Instance& instance, std::uint32_t width, std::uint32_t height) {
  UiPhaseScope layoutPhase(UiPhase::Layout);

  (void)instance.interruptCarousel();

  const auto w = static_cast<float>(width);
  const auto h = static_cast<float>(height);
  const float scale = instance.uiLayoutScale;

  Renderer& renderer = instance.surface->renderTarget().renderer();
  instance.sceneRoot = ui::node({});
  instance.glassConn = bindIslandTone(instance.sceneRoot);
  instance.sceneRoot->setAnimationManager(&instance.animations);
  instance.sceneRoot->setSize(w, h);

  auto input = ui::inputArea({});
  input->setFrameSize(w, h);
  input->setFocusable(true);
  input->setAcceptedButtons(InputArea::buttonMask(BTN_LEFT));
  input->setOnKeyDown([this](const InputArea::KeyData& key) {
    KeyboardEvent event{
        .sym = key.sym,
        .utf32 = key.utf32,
        .modifiers = key.modifiers,
        .pressed = key.pressed,
        .preedit = key.preedit,
    };
    (void)onKeyboardEvent(event);
  });

  input->setOnAxisHandler([this](const InputArea::PointerData& data) -> bool {
    if (data.axis != PointerAxis::Vertical && data.axis != PointerAxis::Horizontal) {
      return false;
    }

    const float steps = data.scrollSteps();
    if (steps == 0.0F) {
      return false;
    }

    cycleSelection(steps > 0.0F ? 1 : -1);
    return true;
  });

  const WindowSwitcherStyleLayout& layout = instance.styleLayout;

  auto panel = ui::inputArea({
      .out = &instance.panel,
      .acceptedButtons = InputArea::buttonMask(BTN_LEFT),
      .frameWidth = layout.panelWidth,
      .frameHeight = layout.panelHeight,
      .participatesInLayout = false,
  });
  panel->addChild(
      ui::box({
          .out = &instance.panelBackground,
          .fill = instance.glassDrawn ? clearColorSpec() : colorSpecFromRole(ColorRole::SolidRegular),
          .border = scaleAlpha(colorSpecFromRole(ColorRole::Stroke), Style::disabledOutlineAlpha),
          .borderWidth = Style::borderWidth,
          .radius = Style::scaledRadiusXl(scale),
          .visible = layout.boxed,
          .participatesInLayout = false,
      })
  );
  std::optional<ColorSpec> iconTint;
  if (m_config != nullptr) {
    iconTint = effectiveShellAppIconColorizationTint(m_config->config().shell);
  }
  const ShellConfig::ShadowConfig shadowConfig =
      m_config != nullptr ? m_config->config().shell.shadow : ShellConfig::ShadowConfig{};
  const float cardRadius = Style::scaledRadiusXl(scale);
  const RoundedRectStyle selectedShadowStyle = ui::surface_shadow::style(
      shadowConfig, 1.0F, ui::surface_shadow::Shape{.radius = Radii{cardRadius, cardRadius, cardRadius, cardRadius}}
  );
  auto strip = ui::inputArea({
      .out = &instance.strip,
      .frameWidth = layout.stripWidth,
      .frameHeight = layout.stripHeight,
      .participatesInLayout = false,
  });
  instance.tiles.clear();
  instance.counterLabel = nullptr;
  instance.countBackground = nullptr;
  const ShellConfig::WindowSwitcherConfig switcherConfig =
      m_config != nullptr ? m_config->config().shell.windowSwitcher : ShellConfig::WindowSwitcherConfig{};
  instance.style = switcherConfig.style;
  if (!m_windows.empty()) {
    for (std::size_t windowIndex = 0; windowIndex < m_windows.size(); ++windowIndex) {
      auto tile = std::make_unique<WindowSwitcherTile>(scale);
      WindowSwitcherTile* tilePtr = tile.get();
      const WindowSwitcherCardTarget& target = layout.cards[windowIndex];
      tile->setCardSize(target.width, target.height);
      tile->setVisible(false);
      tile->setAppIconColorizeTint(iconTint);
      tile->setShadowStyle(selectedShadowStyle);
      tile->setPlate(instance.tilePlate);
      tile->setShowAppIcon(true);
      tile->setOnInvalidate([this] { requestSceneUpdate(); });
      tile->setOnActivate([this, windowIndex] {
        setSelectedIndex(windowIndex);
        activateSelected();
      });
      tile->setOnClose([this, windowIndex] { closeWindowAt(windowIndex); });
      instance.tiles.push_back(tilePtr);
      strip->addChild(std::move(tile));
    }
  }
  panel->addChild(std::move(strip));

  auto captionArea = ui::inputArea({
      .out = &instance.captionArea,
      .acceptedButtons = InputArea::buttonMask(BTN_LEFT),
      .cursorShape = CursorShape::Pointer,
      .participatesInLayout = false,
  });
  captionArea->setOnClick([this](const InputArea::PointerData&) { activateSelected(); });
  captionArea->addChild(instance.caption.build(scale));
  panel->addChild(std::move(captionArea));

  if (true) {
    auto countBackground = ui::box({
        .out = &instance.countBackground,
        .fill = windowSwitcherPlateColor(instance.tilePlate),
        .border = scaleAlpha(colorSpecFromRole(ColorRole::Stroke), Style::disabledOutlineAlpha),
        .borderWidth = Style::borderWidth,
        .radius = Style::scaledRadiusMd(scale),
        .width = layout.countWidth,
        .height = layout.countHeight,
        .participatesInLayout = false,
    });
    countBackground->addChild(
        ui::label({
            .out = &instance.counterLabel,
            .fontSize = Style::fontSizeCaption * scale,
            .fontWeight = FontWeight::Medium,
            .color = colorSpecFromRole(ColorRole::Label2),
            .participatesInLayout = false,
        })
    );
    panel->addChild(std::move(countBackground));
  }

  panel->addChild(
      ui::label({
          .out = &instance.emptyLabel,
          .text = i18n::tr("window-switcher.empty"),
          .fontSize = Style::fontSizeBody * scale,
          .color = colorSpecFromRole(ColorRole::Label1),
          .textAlign = TextAlign::Center,
          .visible = m_windows.empty(),
          .participatesInLayout = false,
      })
  );

  input->addChild(std::move(panel));

  instance.input = input.get();
  instance.sceneRoot->addChild(std::move(input));
  syncSelection(false);
  instance.sceneRoot->layout(renderer);
  positionPanel(instance, w, h);

  instance.surface->setSceneRoot(instance.sceneRoot.get());
  instance.inputDispatcher.setSceneRoot(instance.sceneRoot.get());
  instance.inputDispatcher.setCursorShapeCallback([this](std::uint32_t serial, CursorShape shape) {
    if (m_wayland != nullptr) {
      m_wayland->setCursorShape(serial, std::to_underlying(shape));
    }
  });
  if (instance.input != nullptr) {
    instance.inputDispatcher.setFocus(instance.input);
  }

  if (instance.panel != nullptr) {
    if (!instance.revealStarted) {
      instance.revealStarted = true;
      driveShown(true);
    } else {
      applyShown(instance);
    }
  }
}
