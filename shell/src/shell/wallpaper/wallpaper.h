#pragma once

#include "config/config_types.h"
#include "core/latest_request.h"
#include "render/core/shared_texture_cache.h"
#include "render/core/wallpaper_types.h"
#include "shell/wallpaper/external_outputs.h"
#include "shell/wallpaper/wallpaper_day.h"
#include "shell/wallpaper/wallpaper_shuffle_state.h"
#include "system/day_night_schedule.h"
#include "wallpaper/live_pace.h"
#include "wallpaper/shown_wallpaper.h"
#include "wallpaper/wallpaper_settings.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class ConfigService;
class IpcService;
class RenderContext;
class WaylandConnection;
enum class ThemeMode : std::uint8_t;
enum class WallpaperTransitionDirection;
struct WallpaperInstance;
struct PointerEvent;
struct WaylandOutput;
struct wl_surface;

namespace noctalia::theme {
  class ThemeService;
}

struct WallpaperChange {
  std::string path;
  std::string connector;
};

class Wallpaper final : public ShownWallpapers {
public:
  Wallpaper();
  ~Wallpaper();

  bool initialize(
      WaylandConnection& wayland, ConfigService* config, RenderContext* renderContext, SharedTextureCache* textureCache,
      noctalia::theme::ThemeService* themeService = nullptr
  );
  void onOutputChange();
  // Mark an output as driven by an external wallpaper source (e.g. an mpvpaper plugin):
  // its Background surface is torn down so the external surface shows through. Runtime-only
  // (not persisted) — it clears on restart and with its owner, and is re-asserted by the owner.
  void setOutputExternallyManaged(std::uint64_t ownerId, const std::string& connector, bool managed);
  void releaseExternallyManagedOutputs(std::uint64_t ownerId);
  [[nodiscard]] std::vector<WallpaperChange> onStateChange();
  // A Focus wallpaper shown on every output instead of the saved paths, which stay unchanged; empty: none.
  void setFocusPath(std::string path);
  void onSecondTick();
  // When automation next needs a tick to rotate, or nullopt while it cannot run.
  // Lets the time source wake for the rotation interval instead of polling.
  [[nodiscard]] std::optional<std::chrono::system_clock::time_point> nextAutomationDeadline() const;
  void onGpuResourcesInvalidated();
  void registerIpc(IpcService& ipc);
  // Apply and persist a wallpaper image. nullopt connector targets all connected
  // outputs plus the default. Returns false if the path does not exist or the
  // connector is unknown. Shared by the wallpaper-set IPC handler and plugin scripts.
  bool applyWallpaperImage(const std::optional<std::string>& connector, const std::string& path);
  // Today's sunrise and sunset, for pictures that follow the time of day; nothing while they are not known.
  using SunTimes = std::function<std::optional<day_night_schedule::SunTimes>()>;
  void setSunTimes(SunTimes times) { m_sunTimes = std::move(times); }
  void setLiveConditions(const LiveConditions& now);
  void setAutomationGate(std::function<bool()> gate);
  [[nodiscard]] bool ownsSurface(wl_surface* surface) const noexcept;
  bool onPointerEvent(const PointerEvent& event);

  // Prefer a landscape image; otherwise use the first available image.
  [[nodiscard]] TextureHandle currentTexture() const;
  [[nodiscard]] std::string currentPath() const;

  [[nodiscard]] ShownWallpaper shownOn(const std::string& connector) const override;

private:
  enum class PickWallpaper {
    Random,
    Previous,
    Next,
  };

  enum class SwitchOutcome {
    Changed,     // at least one output was switched to a new wallpaper
    NoChange,    // wallpapers were found but there was nothing new to switch to
    Unavailable, // wallpaper disabled, target unknown, or no candidate images
  };

  [[nodiscard]] const WallpaperInstance* currentInstance() const;
  [[nodiscard]] bool isConnectorKnown(std::string_view connector) const;
  // Persist a resolved image path to a single connector, or to every connected
  // output plus the default when no connector is given.
  void applyResolvedWallpaper(const std::optional<std::string>& connector, const std::string& resolvedPath);
  void reload();
  void syncInstances();
  void applyStartupAutomation(std::int64_t secondStamp);
  void resetAutomationState();
  void runAutomation(std::int64_t secondStamp);
  [[nodiscard]] bool automationAllowed() const noexcept;
  // The part of the day it is now, and the minutes until the next.
  [[nodiscard]] wallpaper::DayTime dayTime() const;
  // Shows the picture of this part of the day when the part or the choice of pictures changed. A wallpaper picked by
  // hand stays until the next part.
  void followDay();
  // followDay's second half, once a worker has found the part's picture. `before`: chosenPaths() when it was asked.
  void showDayPicture(
      wallpaper::DayPart part, const std::string& picture, const std::map<std::string, std::string>& before
  );
  void forgetShownDay();
  // The default's path (empty key) and each output's.
  [[nodiscard]] std::map<std::string, std::string> chosenPaths() const;
  [[nodiscard]] SwitchOutcome
  switchWallpaperTo(PickWallpaper action, std::optional<std::string_view> connector = std::nullopt);
  [[nodiscard]] ThemeMode directoryThemeMode() const noexcept;
  [[nodiscard]] std::string pickRandomWallpaperPath(
      const std::vector<std::string>& candidates, const std::string& currentPath, std::string_view scope,
      std::string_view source
  );
  [[nodiscard]] std::string pickAutomationWallpaperPath(
      const WallpaperAutomationConfig& automation, std::vector<std::string> candidates, const std::string& currentPath,
      std::string_view scope, std::string_view source
  );
  void createInstance(const WaylandOutput& output);
  void loadWallpaper(WallpaperInstance& instance, const std::string& path);
  void beginWallpaperChange(
      WallpaperInstance& instance, const std::string& path, WallpaperSourceKind kind, SharedTextureCache::Lease image,
      const Color& color
  );
  void onImageChanged(WallpaperInstance& instance);
  // Lets the shown picture's texture go while the surface does not draw.
  void parkSource(WallpaperInstance& instance);
  // Asks for a parked texture again. finishReturn() goes on from there, or failReturn().
  void returnSource(WallpaperInstance& instance);
  void finishReturn(WallpaperInstance& instance);
  void failReturn(WallpaperInstance& instance);
  void startReturnDeadline(WallpaperInstance& instance);
  // Gives the shown picture up for the change that waits for it.
  void loseSource(WallpaperInstance& instance);
  static void cancelLoading(WallpaperInstance& instance);
  static void releaseFirstFrame(WallpaperInstance& instance);
  [[nodiscard]] TextureCoverage textureCoverage(const WallpaperInstance& instance) const;
  // Re-targets every leased image of the instance after an output or fill mode change.
  void refreshTextureCoverage(WallpaperInstance& instance);
  // Turns a running transition that has `path` at one of its ends towards it; false when it has not.
  bool redirectActiveTransition(WallpaperInstance& instance, const std::string& path);
  // Makes the picture on screen the source of the next transition.
  void freezeTransition(WallpaperInstance& instance);
  void releaseFrozenFrame(WallpaperInstance& instance);
  // Makes the frame on screen, moved parts and all, the source of the change that starts. False: it could not.
  bool freezeFrame(WallpaperInstance& instance);
  void updateLive(WallpaperInstance& instance);
  void startTransition(WallpaperInstance& instance);
  void startTransitionAnimation(WallpaperInstance& instance, float fromTime, WallpaperTransitionDirection direction);
  void finishTransition(WallpaperInstance& instance);
  void settleTransition(WallpaperInstance& instance);
  void promotePendingWallpaper(WallpaperInstance& instance);
  void discardPendingWallpaper(WallpaperInstance& instance);
  void updateRendererState(WallpaperInstance& instance);
  void releaseInstanceTextures(WallpaperInstance& inst);

  WaylandConnection* m_wayland = nullptr;
  ConfigService* m_config = nullptr;
  std::string m_focusPath;
  [[nodiscard]] std::string shownPath(const std::string& connector) const;
  [[nodiscard]] Color fillColorOf(const WallpaperInstance& instance) const;
  RenderContext* m_renderContext = nullptr;
  SharedTextureCache* m_textureCache = nullptr;
  noctalia::theme::ThemeService* m_themeService = nullptr;
  bool m_wallpaperEnabled = false;
  WallpaperConfig m_lastWallpaperConfig{};
  std::int64_t m_lastAutomationSecondStamp = -1;
  std::int64_t m_lastAutomationSwitchSecond = -1;
  std::function<bool()> m_automationGate;
  LiveConditions m_liveConditions;
  SunTimes m_sunTimes;
  std::optional<wallpaper::DayPart> m_shownPart; // nullopt: followDay has not run with these pictures
  std::optional<wallpaper::DayPart> m_lookingPart; // the part a worker looks for the picture of
  LatestRequest m_dayLook;
  bool m_restoreShownPart = false; // the first look after the start asks whether its picture was shown already
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  wallpaper::ShuffleState m_shuffleState;
  Signal<>::ScopedConnection m_paletteConn;
  std::vector<std::unique_ptr<WallpaperInstance>> m_instances;
  wallpaper::ExternalOutputs m_externallyManagedOutputs;
};
