#include "shell/wallpaper/wallpaper.h"

#include "config/config_service.h"
#include "core/blocking_pool.h"
#include "core/shared_worker.h"
#include "core/sys/sys.h"
#include "core/files/directory_scanner.h"
#include "core/log.h"
#include "core/random.h"
#include "core/input/cursor_shape.h"
#include "ipc/ipc_service.h"
#include "protocols/xdg_dirs.h"
#include "render/animation/animation.h"
#include "render/backend/render_backend.h"
#include "render/core/image_file_loader.h"
#include "render/core/render_styles.h"
#include "render/core/shared_texture_cache.h"
#include "render/render_context.h"
#include "shell/wallpaper/wallpaper_geometry.h"
#include "shell/wallpaper/wallpaper_instance.h"
#include "shell/wallpaper/wallpaper_paths.h"
#include "shell/wallpaper/wallpaper_shuffle_state.h"
#include "theme/theme_service.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/palette.h"
#include "util/file_utils.h"
#include "util/string_utils.h"
#include "wayland/wayland_connection.h"
#include "wayland/wayland_seat.h"

#include <algorithm>
#include <memory>
#include <map>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <format>
#include <optional>
#include <string_view>
#include <system_error>
#include <utility>

#include <cerrno>
#include <csignal>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

using Random::randomFloat;

namespace {

  // Timer: the wallpaper transition runs for its configured duration, independent of the motion settings.
  constexpr Easing kWallpaperTransitionEasing = Easing::EaseInOutCubic;
  constexpr std::string_view kGlobalShuffleScope = "global";
  constexpr std::string_view kStateOwner = "wallpaper"; // state.toml
  constexpr std::string_view kStateDay = "day_part";
  // A colour wallpaper of its own, so that the lost picture's path can be picked again.
  constexpr std::string_view kClearWallpaper = "color:#00000000";

  // Same 15 s window as the compositor's HeldFrame::loginHandoff: it then crosses from the greeter's frame itself.
  [[nodiscard]] bool loginHandoff() {
    const char* value = std::getenv("ANDROMEDA_LOGIN_HANDOFF");
    if (value == nullptr) {
      return false;
    }
    char* end = nullptr;
    const long long stamp = std::strtoll(value, &end, 10);
    const long long now = static_cast<long long>(std::time(nullptr));
    return end != value && *end == '\0' && stamp <= now && now - stamp <= 15;
  }

  [[nodiscard]] std::string outputShuffleScope(std::string_view connector) {
    return std::string("output:").append(connector);
  }

  [[nodiscard]] Color defaultWallpaperColor() { return rgba(0.0F, 0.0F, 0.0F, 1.0F); }

  [[nodiscard]] float transitionProgressForTime(float time) {
    return applyEasing(kWallpaperTransitionEasing, std::clamp(time, 0.0F, 1.0F));
  }

  void setTransitionTime(WallpaperInstance& instance, float time) {
    instance.transitionTime = std::clamp(time, 0.0F, 1.0F);
  }

  [[nodiscard]] float transitionTargetTime(WallpaperTransitionDirection direction) {
    return direction == WallpaperTransitionDirection::Forward ? 1.0F : 0.0F;
  }

  [[nodiscard]] std::optional<WallpaperTransitionDirection>
  directionForPath(const WallpaperInstance& instance, const std::string& path) {
    if (path == instance.currentPath && instance.frozenFrame == nullptr) {
      return WallpaperTransitionDirection::Reverse;
    }

    if (path == instance.pendingPath) {
      return WallpaperTransitionDirection::Forward;
    }

    return std::nullopt;
  }

  [[nodiscard]] std::optional<WallpaperFileId> fileId(const std::string& path) {
    struct stat st {};
    if (::stat(path.c_str(), &st) != 0) {
      return std::nullopt;
    }
    return WallpaperFileId{
        static_cast<std::int64_t>(st.st_dev), static_cast<std::int64_t>(st.st_ino), sys::mtimeNs(st),
        sys::ctimeNs(st), static_cast<std::int64_t>(st.st_size)
    };
  }

  // A file written between the pin and the decode is not the picture that was pinned.
  void confirmLeasedFile(WallpaperInstance& instance, const std::string& path) {
    const auto it = instance.leasedFiles.find(path);
    if (it != instance.leasedFiles.end() && fileId(path) != it->second) {
      instance.leasedFiles.erase(it);
    }
  }

  // One folder per shell process: a second shell on the same cache (a nested session) leaves these copies alone.
  [[nodiscard]] std::filesystem::path sourceCopyDir() {
    const std::string cache = xdg::cacheHome();
    return cache.empty() ? std::filesystem::path{}
                         : std::filesystem::path(cache) / "andromeda" / "wallpaper" / std::to_string(::getpid());
  }

  // The wallpaper this output ends on when nothing else is picked.
  [[nodiscard]] const std::string& headingPath(const WallpaperInstance& instance) {
    if (!instance.resumePath.empty()) {
      return instance.resumePath;
    }
    if (!instance.loadingPath.empty()) {
      return instance.loadingPath;
    }
    const bool leavesCurrent =
        instance.transitioning && instance.transitionDirection == WallpaperTransitionDirection::Forward;
    return leavesCurrent ? instance.pendingPath : instance.currentPath;
  }

  TransitionParams randomizeParams(WallpaperTransition type, float smoothness, float aspectRatio) {
    TransitionParams params;
    params.smoothness = smoothness;
    params.aspectRatio = aspectRatio;

    switch (type) {
    case WallpaperTransition::Wipe:
      params.direction = std::floor(randomFloat(0.0F, 4.0F));
      break;
    case WallpaperTransition::Disc:
      params.centerX = randomFloat(0.2F, 0.8F);
      params.centerY = randomFloat(0.2F, 0.8F);
      break;
    case WallpaperTransition::Stripes:
      params.stripeCount = std::round(randomFloat(4.0F, 24.0F));
      params.angle = randomFloat(0.0F, 360.0F);
      break;
    case WallpaperTransition::Zoom:
      break;
    case WallpaperTransition::Honeycomb:
      params.cellSize = randomFloat(0.02F, 0.06F);
      params.centerX = randomFloat(0.2F, 0.8F);
      params.centerY = randomFloat(0.2F, 0.8F);
      break;
    case WallpaperTransition::Vortex:
      params.centerX = randomFloat(0.2F, 0.8F);
      params.centerY = randomFloat(0.2F, 0.8F);
      break;
    case WallpaperTransition::Pixel:
      params.cellSize = randomFloat(0.02F, 0.05F);
      params.centerX = randomFloat(0.2F, 0.8F);
      params.centerY = randomFloat(0.2F, 0.8F);
      break;
    case WallpaperTransition::Diamond:
      params.cellSize = randomFloat(0.0345F, 0.069F);
      params.centerX = randomFloat(0.2F, 0.8F);
      params.centerY = randomFloat(0.2F, 0.8F);
      break;
    case WallpaperTransition::Golden:
      params.centerX = randomFloat(0.2F, 0.8F);
      params.centerY = randomFloat(0.2F, 0.8F);
      params.angle = randomFloat(0.0F, 360.0F);
      break;
    case WallpaperTransition::Melt:
      params.angle = randomFloat(0.0F, 360.0F);
      break;
    case WallpaperTransition::Fade:
    default:
      break;
    }

    return params;
  }

  [[nodiscard]] std::optional<std::string>
  resolveWallpaperPath(std::string_view path, std::optional<std::string_view> callerCwd = std::nullopt) {
    if (path.empty()) {
      return std::nullopt;
    }
    if (path.starts_with("color:")) {
      return std::string(path);
    }
    const std::filesystem::path resolved = FileUtils::resolvePath(path, callerCwd);
    std::error_code ec;
    if (std::filesystem::is_regular_file(resolved, ec)) {
      return resolved.string();
    }
    return std::nullopt;
  }

  struct WallpaperSetParsed {
    std::optional<std::string> connector;
    std::string path;
  };

  template <typename IsConnectorFn>
  [[nodiscard]] WallpaperSetParsed parseWallpaperSetTokens(
      const std::vector<std::string>& tokens, IsConnectorFn&& isConnector, std::optional<std::string_view> callerCwd
  ) {
    if (tokens.size() == 1) {
      return {.connector = std::nullopt, .path = tokens[0]};
    }

    const std::string allJoined = StringUtils::join(tokens, " ");
    if (resolveWallpaperPath(allJoined, callerCwd).has_value()) {
      return {.connector = std::nullopt, .path = allJoined};
    }

    if (isConnector(tokens[0])) {
      return {
          .connector = tokens[0],
          .path = StringUtils::join(std::vector<std::string>(tokens.begin() + 1, tokens.end()), " "),
      };
    }

    return {.connector = std::nullopt, .path = allJoined};
  }

  void
  walkWallpaperCandidates(const std::filesystem::path& directory, std::vector<std::string>& out) {
    out.clear();
    std::error_code ec;
    if (!std::filesystem::exists(directory, ec) || !std::filesystem::is_directory(directory, ec)) {
      return;
    }

    for (const auto& entry : std::filesystem::directory_iterator(
             directory, std::filesystem::directory_options::skip_permission_denied, ec
         )) {
      if (ec) {
        break;
      }
      std::error_code typeEc;
      if (!entry.is_regular_file(typeEc) || typeEc) {
        continue;
      }
      if (DirectoryScanner::isImagePath(entry.path())) {
        out.push_back(entry.path().string());
      }
    }
  }

  // A rotation reads the last scan of its folder and asks the SharedWorker for a fresh one past kRewalk, so the
  // scan runs on the main thread only the first time a folder is used.
  void collectWallpaperCandidates(const std::filesystem::path& directory, std::vector<std::string>& out) {
    struct Cached {
      std::vector<std::string> paths;
      std::chrono::steady_clock::time_point walkedAt;
      bool walking = false;
    };
    constexpr auto kRewalk = std::chrono::seconds(60);
    static std::map<std::string, Cached> cache;
    static const auto alive = std::make_shared<int>(0);
    const std::string key = directory.string();
    auto it = cache.find(key);
    if (it == cache.end()) {
      Cached fresh;
      walkWallpaperCandidates(directory, fresh.paths);
      fresh.walkedAt = std::chrono::steady_clock::now();
      it = cache.emplace(key, std::move(fresh)).first;
    } else if (!it->second.walking && std::chrono::steady_clock::now() - it->second.walkedAt >= kRewalk) {
      it->second.walking = true;
      SharedWorker::instance().post<std::vector<std::string>>(
          alive,
          [directory] {
            std::vector<std::string> paths;
            walkWallpaperCandidates(directory, paths);
            return paths;
          },
          [key](std::vector<std::string> paths) {
            Cached& entry = cache[key];
            entry.paths = std::move(paths);
            entry.walkedAt = std::chrono::steady_clock::now();
            entry.walking = false;
          }
      );
    }
    out = it->second.paths;
  }

  bool lessCaseInsensitive(std::string_view a, std::string_view b) {
    return StringUtils::naturalCaseInsensitiveLess(a, b);
  }

  std::string pickAlphabeticalWallpaperPath(
      std::vector<std::string> candidates, const std::string& currentPath, int direction = 1
  ) {
    if (candidates.empty()) {
      return {};
    }
    std::ranges::sort(candidates, [](const std::string& a, const std::string& b) { return lessCaseInsensitive(a, b); });
    if (candidates.size() == 1) {
      return candidates.front();
    }

    const auto it = std::ranges::find(candidates, currentPath);
    if (it == candidates.end()) {
      return candidates.front();
    }
    const auto n = candidates.size();
    const auto idx = static_cast<std::size_t>(std::distance(candidates.begin(), it));
    const std::size_t step = (direction < 0) ? n - 1 : 1;
    return candidates[(idx + step) % n];
  }

  bool wallpaperOutputEnabled(const WallpaperConfig& config, const WaylandOutput& output) {
    if (const auto* ovr = wallpaper::findWallpaperMonitorOverride(config, output); ovr != nullptr && ovr->enabled) {
      return *ovr->enabled;
    }
    return true;
  }

  constexpr Logger kLog("wallpaper");

  void discardFile(const std::filesystem::path& file) {
    std::error_code ec;
    std::filesystem::remove(file, ec);
    if (ec) {
      kLog.warn("failed to remove {}: {}", file.string(), ec.message());
    }
  }

  // No lease made from the copy may be alive.
  void removeSourceCopy(WallpaperInstance& instance) {
    if (!instance.copyFile.empty()) {
      discardFile(instance.copyFile);
    }
    instance.copyFile.clear();
    instance.copyOf.reset();
    instance.copyFailedFor.reset();
  }

  // Copies an earlier run left behind.
  void removeStaleSourceCopies() {
    const std::filesystem::path dir = sourceCopyDir().parent_path();
    if (dir.empty()) {
      return;
    }
    std::error_code ec;
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
      // A folder of this pid is an earlier process's; one of a pid that runs belongs to another shell.
      const std::string name = it->path().filename().string();
      const bool pidName = !name.empty() && std::ranges::all_of(name, [](unsigned char c) { return std::isdigit(c) != 0; });
      const long pid = pidName ? std::strtol(name.c_str(), nullptr, 10) : 0;
      if (pid > 0 && pid != ::getpid() && (::kill(static_cast<pid_t>(pid), 0) == 0 || errno != ESRCH)) {
        continue;
      }
      std::error_code removeError;
      std::filesystem::remove_all(it->path(), removeError);
      if (removeError) {
        kLog.warn("failed to remove {}: {}", it->path().string(), removeError.message());
      }
    }
    if (ec && ec != std::errc::no_such_file_or_directory) {
      kLog.warn("failed to read {}: {}", dir.string(), ec.message());
    }
  }

  Color resolveWallpaperFillColor(const WallpaperConfig& config, const WaylandOutput& output) {
    const ColorSpec* fillColor = nullptr;
    if (const auto* ovr = wallpaper::findWallpaperMonitorOverride(config, output); ovr != nullptr && ovr->fillColor) {
      fillColor = &*ovr->fillColor;
    } else if (config.fillColor) {
      fillColor = &*config.fillColor;
    }

    if (fillColor == nullptr) {
      return rgba(0.0F, 0.0F, 0.0F, 0.0F);
    }
    return resolveColorSpec(*fillColor);
  }

  bool parseColorWallpaperPath(std::string_view path, Color& out) {
    constexpr std::string_view kPrefix = "color:";
    if (!path.starts_with(kPrefix)) {
      return false;
    }
    return tryParseHexColor(path.substr(kPrefix.size()), out);
  }

} // namespace

Wallpaper::Wallpaper() {
  const std::string stateDir = FileUtils::stateDir();
  if (!stateDir.empty()) {
    m_shuffleState.setStatePath(std::filesystem::path(stateDir) / "wallpaper_shuffle.json");
  }
}

Wallpaper::~Wallpaper() {
  for (auto& inst : m_instances) {
    releaseInstanceTextures(*inst);
  }
}

const WallpaperInstance* Wallpaper::currentInstance() const {
  const WallpaperInstance* firstAvailable = nullptr;
  for (const auto& inst : m_instances) {
    const TextureHandle texture = inst->currentImage.texture();
    if ((!texture.valid() && !inst->sourceReleased) || inst->currentPath.empty()) {
      continue;
    }
    if (inst->sourceReleased ? inst->releasedLandscape : texture.sourceWidth > texture.sourceHeight) {
      return inst.get();
    }
    if (firstAvailable == nullptr) {
      firstAvailable = inst.get();
    }
  }
  return firstAvailable;
}

TextureHandle Wallpaper::currentTexture() const {
  const WallpaperInstance* inst = currentInstance();
  return inst != nullptr ? inst->currentImage.texture() : TextureHandle{};
}

std::string Wallpaper::currentPath() const {
  const WallpaperInstance* inst = currentInstance();
  return inst != nullptr ? inst->currentPath : std::string{};
}

bool Wallpaper::ownsSurface(wl_surface* surface) const noexcept {
  if (surface == nullptr) {
    return false;
  }
  for (const auto& instance : m_instances) {
    if (instance->surface != nullptr && instance->surface->wlSurface() == surface) {
      return true;
    }
  }
  return false;
}

bool Wallpaper::onPointerEvent(const PointerEvent& event) {
  if (!m_wallpaperEnabled || m_instances.empty() || m_wayland == nullptr) {
    return false;
  }

  wl_surface* eventSurface = WaylandSurface::wlOf(event.surface);
  if (eventSurface == nullptr) {
    eventSurface = m_wayland->lastPointerSurface();
  }
  if (!ownsSurface(eventSurface)) {
    return false;
  }

  if (event.type == PointerEvent::Type::Enter || event.type == PointerEvent::Type::Motion) {
    const std::uint32_t serial = event.serial != 0 ? event.serial : m_wayland->lastInputSerial();
    if (serial != 0) {
      m_wayland->setCursorShape(serial, std::to_underlying(CursorShape::Default));
    }
  }

  return true;
}

void Wallpaper::onGpuResourcesInvalidated() {
  // The texture cache re-uploads leased images after a reset; onImageChanged() applies them as they land.
  for (auto& inst : m_instances) {
    if (inst->frozenFrame != nullptr) {
      // Its pixels went with the old context.
      inst->animations.cancel(inst->transitionAnimId);
      finishTransition(*inst);
      continue;
    }
    updateRendererState(*inst);
    if (inst->surface != nullptr) {
      inst->surface->requestRedraw();
    }
  }
}

bool Wallpaper::initialize(
    WaylandConnection& wayland, ConfigService* config, RenderContext* renderContext, SharedTextureCache* textureCache,
    noctalia::theme::ThemeService* themeService
) {
  m_wayland = &wayland;
  m_config = config;
  m_renderContext = renderContext;
  m_textureCache = textureCache;
  m_themeService = themeService;
  removeStaleSourceCopies();

  // Register reload callback unconditionally so toggling enabled in config works.
  m_config->addReloadCallback([this] { reload(); }, "wallpaper");
  m_paletteConn = paletteChanged().connect([this] {
    for (auto& inst : m_instances) {
      updateRendererState(*inst);
      if (inst->surface != nullptr) {
        inst->surface->requestRedraw();
      }
    }
  });

  if (!m_config->config().wallpaper.enabled) {
    m_wallpaperEnabled = false;
    m_lastWallpaperConfig = m_config->config().wallpaper;
    kLog.info("disabled in config");
    return true;
  }

  resetAutomationState();
  m_wallpaperEnabled = true;
  m_lastWallpaperConfig = m_config->config().wallpaper;
  restoreShownPart();
  applyStartupAutomation(
      std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count()
  );
  return true;
}

void Wallpaper::reload() {
  const auto& wallpaperConfig = m_config->config().wallpaper;
  const bool nowEnabled = wallpaperConfig.enabled;

  if (nowEnabled && m_wallpaperEnabled && wallpaperConfig == m_lastWallpaperConfig) {
    return;
  }

  kLog.info("reloading config");

  const bool wasEnabled = m_wallpaperEnabled;

  if (!nowEnabled) {
    resetAutomationState();
    m_wallpaperEnabled = false;
    // Wallpaper disabled, full teardown
    for (auto& inst : m_instances) {
      releaseInstanceTextures(*inst);
    }
    m_instances.clear();
    m_lastWallpaperConfig = wallpaperConfig;
    return;
  }

  if (!wasEnabled) {
    resetAutomationState();
  }
  m_wallpaperEnabled = true;
  if (wallpaperConfig.automation != m_lastWallpaperConfig.automation) {
    m_shownPart.reset(); // the pictures of the day may be others now
  }
  m_lastWallpaperConfig = wallpaperConfig;

  // Wallpaper remains (or becomes) enabled, sync instances without teardown
  // to avoid flickering. syncInstances handles monitor override changes
  // (adds/removes instances) without disturbing existing surfaces.
  syncInstances();

  // Refresh renderer state on all instances to pick up fill mode / smoothness
  // changes that take effect immediately without a texture reload.
  for (auto& inst : m_instances) {
    refreshTextureCoverage(*inst);
    updateRendererState(*inst);
    inst->surface->requestRedraw();
  }
}

void Wallpaper::onOutputChange() {
  if (m_config == nullptr || !m_config->config().wallpaper.enabled) {
    return;
  }
  syncInstances();
  for (auto& inst : m_instances) {
    refreshTextureCoverage(*inst);
  }

  // Span fill mode maps a single image across the whole desktop, so a geometry
  // change on any output shifts the slice shown on every other output. Refresh
  // all instances; the node setters no-op when the span geometry is unchanged.
  if (m_config->config().wallpaper.fillMode == WallpaperFillMode::Span) {
    for (auto& inst : m_instances) {
      updateRendererState(*inst);
      if (inst->surface != nullptr) {
        inst->surface->requestRedraw();
      }
    }
  }
}

std::string Wallpaper::shownPath(const std::string& connector) const {
  return m_focusPath.empty() ? m_config->getWallpaperPath(connector) : m_focusPath;
}

void Wallpaper::setFocusPath(std::string path) {
  if (path == m_focusPath) {
    return;
  }
  m_focusPath = std::move(path);
  (void)onStateChange();
}

std::vector<WallpaperChange> Wallpaper::onStateChange() {
  kLog.info("state file changed, checking for updates");

  std::vector<WallpaperChange> changes;
  for (auto& inst : m_instances) {
    auto newPath = shownPath(inst->connectorName);
    if (inst->surface == nullptr || inst->wallpaperNode == nullptr) {
      continue;
    }

    if (newPath.empty()) {
      if (!inst->currentPath.empty()
          || !inst->currentImage.empty()
          || !inst->nextImage.empty()
          || !inst->loadingImage.empty()) {
        changes.push_back({.path = newPath, .connector = inst->connectorName});
        if (inst->transitionAnimId != 0) {
          inst->animations.cancel(inst->transitionAnimId);
          inst->transitionAnimId = 0;
        }
        releaseInstanceTextures(*inst);
        inst->currentSourceKind = WallpaperSourceKind::Image;
        inst->nextSourceKind = WallpaperSourceKind::Image;
        inst->currentColor = rgba(0.0F, 0.0F, 0.0F, 1.0F);
        inst->nextColor = rgba(0.0F, 0.0F, 0.0F, 1.0F);
        inst->currentPath.clear();
        inst->pendingPath.clear();
        inst->transitionTime = 0.0F;
        inst->transitioning = false;
        inst->transitionDirection = WallpaperTransitionDirection::Forward;
        updateRendererState(*inst);
        inst->surface->requestRedraw();
      }
      continue;
    }

    if (newPath == headingPath(*inst)) {
      continue;
    }

    kLog.info("changing {} → {}", inst->connectorName, newPath);
    loadWallpaper(*inst, newPath);
    changes.push_back({.path = newPath, .connector = inst->connectorName});

    const WaylandOutput* output = nullptr;
    if (m_wayland != nullptr) {
      for (const auto& out : m_wayland->outputs()) {
        if (out.name == inst->outputName) {
          output = &out;
          break;
        }
      }
    }
  }

  // Any wallpaper change (manual selection, IPC, or automation) restarts the
  // rotation interval so the next automatic switch is a full interval away.
  if (!changes.empty()) {
    using namespace std::chrono;
    m_lastAutomationSwitchSecond = duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
  }
  return changes;
}

void Wallpaper::onSecondTick() {
  if (m_config == nullptr || !m_config->config().wallpaper.enabled) {
    return;
  }

  using namespace std::chrono;
  const auto secondStamp = duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
  if (secondStamp == m_lastAutomationSecondStamp) {
    return;
  }
  m_lastAutomationSecondStamp = secondStamp;
  runAutomation(secondStamp);
}

std::optional<std::chrono::system_clock::time_point> Wallpaper::nextAutomationDeadline() const {
  if (m_config == nullptr || !m_config->config().wallpaper.enabled) {
    return std::nullopt;
  }
  const auto& automation = m_config->config().wallpaper.automation;
  if (!automation.enabled || m_instances.empty() || !automationAllowed()) {
    return std::nullopt;
  }

  using namespace std::chrono;
  if (automation.order == WallpaperAutomationConfig::Order::TimeOfDay) {
    const wallpaper::DayTime now = dayTime();
    return now.part == m_shownPart ? system_clock::now() + minutes{now.minutesLeft} : system_clock::now();
  }
  // No switch yet: runAutomation() rotates on the very next tick.
  if (m_lastAutomationSwitchSecond < 0) {
    return system_clock::now();
  }
  return system_clock::time_point{
      seconds{m_lastAutomationSwitchSecond + static_cast<std::int64_t>(automation.intervalSeconds)}
  };
}

bool Wallpaper::isConnectorKnown(std::string_view connector) const {
  if (m_wayland == nullptr) {
    return false;
  }
  return std::ranges::any_of(m_wayland->outputs(), [&](const WaylandOutput& out) {
    return !out.connectorName.empty() && out.connectorName == connector;
  });
}

void Wallpaper::applyResolvedWallpaper(const std::optional<std::string>& connector, const std::string& resolvedPath) {
  // Picking a picture that did not come back changes nothing in the config, so its instance hears of it here.
  for (const auto& inst : m_instances) {
    if (inst->returnFailed && inst->currentPath == resolvedPath
        && (!connector.has_value() || inst->connectorName == *connector)) {
      loadWallpaper(*inst, resolvedPath);
    }
  }

  const WaylandOutput* output = nullptr;
  if (connector.has_value() && m_wayland != nullptr) {
    for (const auto& out : m_wayland->outputs()) {
      if (out.connectorName == *connector) {
        output = &out;
        break;
      }
    }
  }

  if (const WallpaperFavorite* favorite = m_config->wallpaperFavorite(resolvedPath); favorite != nullptr) {
    if (connector.has_value()) {
      m_config->applyWallpaperSelection(connector, resolvedPath, favorite, {});
      return;
    }

    std::vector<std::string> connectors;
    if (m_wayland != nullptr) {
      for (const auto& out : m_wayland->outputs()) {
        if (!out.connectorName.empty()) {
          connectors.push_back(out.connectorName);
        }
      }
    }
    m_config->applyWallpaperSelection(std::nullopt, resolvedPath, favorite, connectors);
    return;
  }

  if (connector.has_value()) {
    m_config->setWallpaperPath(connector, resolvedPath);
    return;
  }

  // Match wallpaper panel "All monitors": per-output overrides win over default in
  // getWallpaperPath(), so set every connected output plus default or the image never updates.
  ConfigService::WallpaperBatch batch(*m_config);
  if (m_wayland != nullptr) {
    for (const auto& out : m_wayland->outputs()) {
      if (!out.connectorName.empty()) {
        m_config->setWallpaperPath(out.connectorName, resolvedPath);
      }
    }
  }
  m_config->setWallpaperPath(std::nullopt, resolvedPath);
}

bool Wallpaper::applyWallpaperImage(const std::optional<std::string>& connector, const std::string& path) {
  if (m_config == nullptr) {
    return false;
  }
  if (connector.has_value() && !isConnectorKnown(*connector)) {
    return false;
  }
  const auto resolved = resolveWallpaperPath(path);
  if (!resolved.has_value()) {
    return false;
  }
  applyResolvedWallpaper(connector, *resolved);
  return true;
}

void Wallpaper::registerIpc(IpcService& ipc) {
  auto validateOutputConnector = [this](std::string_view outputConnector) -> std::string {
    if (m_wayland == nullptr || isConnectorKnown(outputConnector)) {
      return {};
    }

    std::vector<std::string> known;
    const auto& outputs = m_wayland->outputs();
    for (const auto& out : outputs) {
      if (!out.connectorName.empty()) {
        known.push_back(out.connectorName);
      }
    }
    const std::string suffix =
        known.empty() ? std::string() : std::string("; known: ") + StringUtils::join(known, ", ");
    return "error: unknown output \"" + std::string(outputConnector) + "\"" + suffix + "\n";
  };

  // Map a switch outcome to an IPC response. NoChange (e.g. a single wallpaper in
  // the directory) is not an error, so it does not use the "error:" prefix.
  const auto switchResponse = [](SwitchOutcome outcome) -> std::string {
    switch (outcome) {
    case SwitchOutcome::Changed:
      return "ok\n";
    case SwitchOutcome::NoChange:
      return "no other wallpaper available to switch to\n";
    case SwitchOutcome::Unavailable:
      return "error: no wallpapers available or wallpaper disabled\n";
    }
    return "error: failed to switch wallpaper\n";
  };

  const auto switchWallpaperHandler = [this, validateOutputConnector,
                                       switchResponse](PickWallpaper action, const std::string& args) -> std::string {
    const auto trimmed = StringUtils::trim(args);
    std::optional<std::string_view> connector;
    if (!trimmed.empty()) {
      if (const std::string err = validateOutputConnector(trimmed); !err.empty()) {
        return err;
      }
      connector = trimmed;
    }
    return switchResponse(switchWallpaperTo(action, connector));
  };

  ipc.bind(noctalia::cli::msg::wallpaperRandom, [switchWallpaperHandler](const std::string& args) -> std::string {
    return switchWallpaperHandler(PickWallpaper::Random, args);
  });

  ipc.bind(noctalia::cli::msg::wallpaperNext, [switchWallpaperHandler](const std::string& args) -> std::string {
    return switchWallpaperHandler(PickWallpaper::Next, args);
  });

  ipc.bind(noctalia::cli::msg::wallpaperPrevious, [switchWallpaperHandler](const std::string& args) -> std::string {
    return switchWallpaperHandler(PickWallpaper::Previous, args);
  });

  ipc.bind(
      noctalia::cli::msg::wallpaperGet,
      [this, validateOutputConnector](const std::string& args) -> std::string {
        if (m_config == nullptr) {
          return "error: wallpaper service not initialized\n";
        }
        const auto tokens = StringUtils::splitWhitespace(StringUtils::trim(args));
        if (tokens.empty()) {
          std::string out = m_config->getDefaultWallpaperPath();
          out.push_back('\n');
          return out;
        }
        if (tokens.size() != 1) {
          return "error: wallpaper-get accepts at most <connector>\n";
        }
        if (const std::string error = validateOutputConnector(tokens[0]); !error.empty()) {
          return error;
        }
        std::string out = m_config->getWallpaperPath(tokens[0]);
        out.push_back('\n');
        return out;
      },
      IpcService::HandlerOptions{.actionEditorVisibility = IpcService::ActionEditorVisibility::Hidden}
  );
  ipc.bind(
      noctalia::cli::msg::wallpaperSet, [this, &ipc, validateOutputConnector](const std::string& args) -> std::string {
        if (m_config == nullptr) {
          return "error: wallpaper service not initialized\n";
        }
        const auto tokens = StringUtils::splitWhitespace(StringUtils::trim(args));
        if (tokens.empty()) {
          return "error: path required (wallpaper-set [<connector>] <path>)\n";
        }

        const std::optional<std::string_view> callerCwd =
            ipc.callerCwd().has_value() ? std::optional<std::string_view>{*ipc.callerCwd()} : std::nullopt;

        const auto isConnector = [&](const std::string& connector) {
          return validateOutputConnector(connector).empty();
        };
        const auto parsed = parseWallpaperSetTokens(tokens, isConnector, callerCwd);
        if (parsed.path.empty()) {
          return "error: path required (wallpaper-set [<connector>] <path>)\n";
        }

        std::optional<std::string> outputConnector = parsed.connector;
        std::string resolved;
        if (const auto path = resolveWallpaperPath(parsed.path, callerCwd); path.has_value()) {
          resolved = *path;
        } else {
          return "error: path does not exist or is not a regular file\n";
        }

        if (outputConnector.has_value()) {
          if (const std::string error = validateOutputConnector(*outputConnector); !error.empty()) {
            return error;
          }
        }
        applyResolvedWallpaper(outputConnector, resolved);
        return "ok\n";
      }
  );
}

void Wallpaper::syncInstances() {
  const auto& outputs = m_wayland->outputs();

  // Remove instances for outputs that no longer exist or are now disabled by monitor override
  std::erase_if(m_instances, [&](const auto& inst) {
    const auto* output = [&] -> const WaylandOutput* {
      for (const auto& out : outputs) {
        if (out.name == inst->outputName)
          return &out;
      }
      return nullptr;
    }();

    if (output == nullptr) {
      kLog.info("removing instance for output {} (disconnected)", inst->outputName);
      releaseInstanceTextures(*inst);
      return true;
    }
    if (!output->done || !output->hasUsableGeometry()) {
      kLog.info("removing instance for output {} (geometry unavailable)", inst->outputName);
      releaseInstanceTextures(*inst);
      return true;
    }

    // Check if a monitor override now disables this output
    if (const auto* ovr = wallpaper::findWallpaperMonitorOverride(m_config->config().wallpaper, *output);
        ovr != nullptr && ovr->enabled && !*ovr->enabled) {
      kLog.info("removing instance for {}: disabled by monitor override", output->connectorName);
      releaseInstanceTextures(*inst);
      return true;
    }

    // An external wallpaper source (e.g. mpvpaper plugin) now owns this output
    if (m_externallyManagedOutputs.contains(output->connectorName)) {
      kLog.info("removing instance for {}: managed by external source", output->connectorName);
      releaseInstanceTextures(*inst);
      return true;
    }

    return false;
  });

  // Create instances for new outputs
  for (const auto& output : outputs) {
    if (!output.done || output.connectorName.empty() || !output.hasUsableGeometry()) {
      continue;
    }

    bool exists =
        std::ranges::any_of(m_instances, [&output](const auto& inst) { return inst->outputName == output.name; });
    if (exists) {
      continue;
    }

    bool enabled = true;
    if (const auto* ovr = wallpaper::findWallpaperMonitorOverride(m_config->config().wallpaper, output);
        ovr != nullptr && ovr->enabled) {
      enabled = *ovr->enabled;
    }
    if (!enabled) {
      kLog.info("skipping {} ({}): disabled by monitor override", output.connectorName, output.description);
      continue;
    }
    if (m_externallyManagedOutputs.contains(output.connectorName)) {
      kLog.info("skipping {} ({}): managed by external source", output.connectorName, output.description);
      continue;
    }

    createInstance(output);
  }
}

void Wallpaper::setOutputExternallyManaged(const std::string& connector, bool managed) {
  if (connector.empty()) {
    return;
  }
  const bool changed =
      managed ? m_externallyManagedOutputs.insert(connector).second : (m_externallyManagedOutputs.erase(connector) > 0);
  if (changed && m_wallpaperEnabled && m_wayland != nullptr) {
    syncInstances();
  }
}

void Wallpaper::resetAutomationState() {
  m_lastAutomationSecondStamp = -1;
  m_lastAutomationSwitchSecond = -1;
  m_shownPart.reset();
}

wallpaper::DayTime Wallpaper::dayTime() const {
  const std::time_t now = std::time(nullptr);
  std::tm local{};
  ::localtime_r(&now, &local);
  const auto sun = m_sunTimes ? m_sunTimes() : std::nullopt;
  constexpr day_night_schedule::SunTimes kNoPlace{.sunrise = 6 * 60, .sunset = 18 * 60};
  return wallpaper::dayTime(local.tm_hour * 60 + local.tm_min, sun.value_or(kNoPlace));
}

std::string Wallpaper::dayPicture(wallpaper::DayPart part) const {
  return wallpaper::dayPicture(m_config->config().wallpaper.automation, part, [](const std::string& path) {
    std::error_code ec;
    return std::filesystem::is_regular_file(path, ec);
  });
}

void Wallpaper::restoreShownPart() {
  const auto& automation = m_config->config().wallpaper.automation;
  if (!automation.enabled || automation.order != WallpaperAutomationConfig::Order::TimeOfDay) {
    return;
  }
  const wallpaper::DayPart part = dayTime().part;
  if (wallpaper::wasShown(
          m_config->stateString(kStateOwner, kStateDay).value_or(""), part, std::time(nullptr), dayPicture(part)
      )) {
    m_shownPart = part;
  }
}

void Wallpaper::followDay() {
  const wallpaper::DayTime now = dayTime();
  if (now.part == m_shownPart) {
    return;
  }
  m_shownPart = now.part;
  const std::string picture = dayPicture(now.part);
  const std::int64_t until = std::time(nullptr) + std::int64_t{now.minutesLeft} * 60;
  (void)m_config->setStateString(kStateOwner, kStateDay, wallpaper::keepShown(now.part, until, picture));
  // Where it is shown already nothing is applied: a favorite would set its theme again at every login.
  const auto elsewhere = [&](const auto& inst) { return m_config->getWallpaperPath(inst->connectorName) != picture; };
  if (!picture.empty()
      && (m_config->getDefaultWallpaperPath() != picture || std::ranges::any_of(m_instances, elsewhere))) {
    kLog.info("this part of the day → {}", picture);
    applyResolvedWallpaper(std::nullopt, picture);
  }
}

void Wallpaper::setAutomationGate(std::function<bool()> gate) { m_automationGate = std::move(gate); }

bool Wallpaper::automationAllowed() const noexcept { return !m_automationGate || m_automationGate(); }

ThemeMode Wallpaper::directoryThemeMode() const noexcept {
  const ThemeMode configured = m_config != nullptr ? shellThemeMode(m_config->config().theme) : ThemeMode::Dark;
  const bool isLight = m_themeService != nullptr ? m_themeService->isLightMode() : configured == ThemeMode::Light;
  return wallpaper::effectiveThemeMode(configured, isLight);
}

std::string Wallpaper::pickRandomWallpaperPath(
    const std::vector<std::string>& candidates, const std::string& currentPath, std::string_view scope,
    std::string_view source
) {
  return m_shuffleState.pick(scope, source, candidates, currentPath, randomFloat(0.0F, 1.0F));
}

std::string Wallpaper::pickAutomationWallpaperPath(
    const WallpaperAutomationConfig& automation, std::vector<std::string> candidates, const std::string& currentPath,
    std::string_view scope, std::string_view source
) {
  return automation.order == WallpaperAutomationConfig::Order::Alphabetical
      ? pickAlphabeticalWallpaperPath(std::move(candidates), currentPath)
      : pickRandomWallpaperPath(candidates, currentPath, scope, source);
}

void Wallpaper::applyStartupAutomation(std::int64_t secondStamp) {
  const auto& wallpaper = m_config->config().wallpaper;
  const auto& automation = wallpaper.automation;
  if (!automation.enabled || m_wayland == nullptr || !automationAllowed()) {
    return;
  }

  if (automation.order == WallpaperAutomationConfig::Order::TimeOfDay) {
    const auto ready = [](const WaylandOutput& output) { return output.done && !output.connectorName.empty(); };
    if (std::ranges::any_of(m_wayland->outputs(), ready)) {
      followDay();
    }
    return;
  }

  const auto& outputs = m_wayland->outputs();
  const ThemeMode mode = directoryThemeMode();
  bool attempted = false;

  ConfigService::WallpaperBatch batch(*m_config);

  if (wallpaper.perMonitorDirectories) {
    for (const auto& output : outputs) {
      if (!output.done
          || output.connectorName.empty()
          || !output.hasUsableGeometry()
          || !wallpaperOutputEnabled(wallpaper, output)) {
        continue;
      }

      attempted = true;
      const std::string dir = wallpaper::resolveWallpaperDirectory(wallpaper, output, mode);
      std::vector<std::string> candidates;
      collectWallpaperCandidates(dir, candidates);
      if (candidates.empty()) {
        continue;
      }

      const std::string currentPath = m_config->getWallpaperPath(output.connectorName);
      const std::string picked = pickAutomationWallpaperPath(
          automation, std::move(candidates), currentPath, outputShuffleScope(output.connectorName), dir
      );
      if (picked.empty() || picked == currentPath) {
        continue;
      }

      if (const WallpaperFavorite* favorite = m_config->wallpaperFavorite(picked); favorite != nullptr) {
        m_config->applyWallpaperSelection(output.connectorName, picked, favorite, {});
      } else {
        m_config->setWallpaperPath(output.connectorName, picked);
      }
      kLog.info("startup automation set {} → {}", output.connectorName, picked);
    }
  } else {
    for (const auto& output : outputs) {
      if (output.done
          && !output.connectorName.empty()
          && output.hasUsableGeometry()
          && wallpaperOutputEnabled(wallpaper, output)) {
        attempted = true;
        break;
      }
    }

    if (attempted) {
      const std::string dir = wallpaper::resolveGlobalWallpaperDirectory(wallpaper, mode);
      std::vector<std::string> candidates;
      collectWallpaperCandidates(dir, candidates);
      if (!candidates.empty()) {
        const std::string currentDefault = m_config->getDefaultWallpaperPath();
        const std::string picked =
            pickAutomationWallpaperPath(automation, std::move(candidates), currentDefault, kGlobalShuffleScope, dir);
        if (!picked.empty()) {
          if (const WallpaperFavorite* favorite = m_config->wallpaperFavorite(picked); favorite != nullptr) {
            std::vector<std::string> connectors;
            for (const auto& output : outputs) {
              if (output.done
                  && !output.connectorName.empty()
                  && output.hasUsableGeometry()
                  && wallpaperOutputEnabled(wallpaper, output)) {
                connectors.push_back(output.connectorName);
              }
            }
            m_config->applyWallpaperSelection(std::nullopt, picked, favorite, connectors);
          } else {
            for (const auto& output : outputs) {
              if (output.done
                  && !output.connectorName.empty()
                  && output.hasUsableGeometry()
                  && wallpaperOutputEnabled(wallpaper, output)) {
                m_config->setWallpaperPath(output.connectorName, picked);
              }
            }
            m_config->setWallpaperPath(std::nullopt, picked);
          }
          kLog.info("startup automation set all outputs → {}", picked);
        }
      }
    }
  }

  if (attempted) {
    m_lastAutomationSecondStamp = secondStamp;
    m_lastAutomationSwitchSecond = secondStamp;
  }
}

void Wallpaper::runAutomation(std::int64_t secondStamp) {
  const auto& wallpaper = m_config->config().wallpaper;
  const auto& automation = wallpaper.automation;
  if (!automation.enabled || m_instances.empty() || !automationAllowed()) {
    return;
  }
  if (automation.order == WallpaperAutomationConfig::Order::TimeOfDay) {
    followDay();
    return;
  }

  if (m_lastAutomationSwitchSecond >= 0
      && (secondStamp - m_lastAutomationSwitchSecond) < static_cast<std::int64_t>(automation.intervalSeconds)) {
    return;
  }

  const ThemeMode mode = directoryThemeMode();

  ConfigService::WallpaperBatch batch(*m_config);

  if (wallpaper.perMonitorDirectories) {
    for (const auto& inst : m_instances) {
      if (inst->connectorName.empty()) {
        continue;
      }
      const WaylandOutput* output = nullptr;
      if (m_wayland != nullptr) {
        for (const auto& out : m_wayland->outputs()) {
          if (out.output == inst->output) {
            output = &out;
            break;
          }
        }
      }
      std::vector<std::string> candidates;
      const std::string dir = output != nullptr ? wallpaper::resolveWallpaperDirectory(wallpaper, *output, mode)
                                                : wallpaper::resolveGlobalWallpaperDirectory(wallpaper, mode);
      collectWallpaperCandidates(dir, candidates);
      if (candidates.empty()) {
        continue;
      }
      const std::string currentPath = m_config->getWallpaperPath(inst->connectorName);
      const std::string picked = pickAutomationWallpaperPath(
          automation, std::move(candidates), currentPath, outputShuffleScope(inst->connectorName), dir
      );
      if (picked.empty() || picked == currentPath) {
        continue;
      }
      if (const WallpaperFavorite* favorite = m_config->wallpaperFavorite(picked); favorite != nullptr) {
        m_config->applyWallpaperSelection(inst->connectorName, picked, favorite, {});
      } else {
        m_config->setWallpaperPath(inst->connectorName, picked);
      }
      kLog.info("automation set {} → {}", inst->connectorName, picked);
    }
  } else {
    std::vector<std::string> candidates;
    const std::string dir = wallpaper::resolveGlobalWallpaperDirectory(wallpaper, mode);
    collectWallpaperCandidates(dir, candidates);
    if (!candidates.empty()) {
      const std::string currentDefault = m_config->getDefaultWallpaperPath();
      const std::string picked =
          pickAutomationWallpaperPath(automation, std::move(candidates), currentDefault, kGlobalShuffleScope, dir);
      if (!picked.empty()) {
        if (const WallpaperFavorite* favorite = m_config->wallpaperFavorite(picked); favorite != nullptr) {
          std::vector<std::string> connectors;
          connectors.reserve(m_instances.size());
          for (const auto& inst : m_instances) {
            if (!inst->connectorName.empty()) {
              connectors.push_back(inst->connectorName);
            }
          }
          m_config->applyWallpaperSelection(std::nullopt, picked, favorite, connectors);
        } else {
          for (const auto& inst : m_instances) {
            if (!inst->connectorName.empty()) {
              m_config->setWallpaperPath(inst->connectorName, picked);
            }
          }
          m_config->setWallpaperPath(std::nullopt, picked);
        }
        kLog.info("automation set all outputs → {}", picked);
      }
    }
  }
  m_lastAutomationSwitchSecond = secondStamp;
}

Wallpaper::SwitchOutcome Wallpaper::switchWallpaperTo(PickWallpaper action, std::optional<std::string_view> connector) {
  if (m_config == nullptr || !m_config->config().wallpaper.enabled || m_instances.empty()) {
    return SwitchOutcome::Unavailable;
  }

  const auto& wallpaper = m_config->config().wallpaper;
  const ThemeMode mode = directoryThemeMode();

  const auto pick = [this, action](
                        std::vector<std::string> candidates, const std::string& currentPath, std::string_view scope,
                        std::string_view source
                    ) -> std::string {
    switch (action) {
    case PickWallpaper::Random:
      return pickRandomWallpaperPath(candidates, currentPath, scope, source);
    case PickWallpaper::Next:
      return pickAlphabeticalWallpaperPath(std::move(candidates), currentPath, 1);
    case PickWallpaper::Previous:
      return pickAlphabeticalWallpaperPath(std::move(candidates), currentPath, -1);
    }
    return {};
  };

  if (connector.has_value()) {
    if (m_wayland != nullptr) {
      const auto& outputs = m_wayland->outputs();
      const bool found = std::ranges::any_of(outputs, [&](const WaylandOutput& out) {
        return !out.connectorName.empty() && out.connectorName == *connector;
      });
      if (!found) {
        return SwitchOutcome::Unavailable;
      }
    }

    WallpaperInstance* targetInst = nullptr;
    for (const auto& inst : m_instances) {
      if (inst->connectorName == *connector) {
        targetInst = inst.get();
        break;
      }
    }
    if (targetInst == nullptr) {
      return SwitchOutcome::Unavailable;
    }

    const WaylandOutput* output = nullptr;
    if (m_wayland != nullptr) {
      for (const auto& out : m_wayland->outputs()) {
        if (out.output == targetInst->output) {
          output = &out;
          break;
        }
      }
    }
    std::vector<std::string> candidates;
    const std::string dir = output != nullptr ? wallpaper::resolveWallpaperDirectory(wallpaper, *output, mode)
                                              : wallpaper::resolveGlobalWallpaperDirectory(wallpaper, mode);
    collectWallpaperCandidates(dir, candidates);
    if (candidates.empty()) {
      return SwitchOutcome::Unavailable;
    }
    const std::string currentPath = m_config->getWallpaperPath(std::string(*connector));
    const std::string picked = pick(std::move(candidates), currentPath, outputShuffleScope(*connector), dir);
    if (picked.empty() || picked == currentPath) {
      return SwitchOutcome::NoChange;
    }
    m_config->setWallpaperPath(std::string(*connector), picked);
    kLog.info("ipc set {} → {}", *connector, picked);
    return SwitchOutcome::Changed;
  }

  ConfigService::WallpaperBatch batch(*m_config);
  bool anyChanged = false;
  bool sawCandidates = false;

  if (wallpaper.perMonitorDirectories) {
    for (const auto& inst : m_instances) {
      if (inst->connectorName.empty()) {
        continue;
      }
      const WaylandOutput* output = nullptr;
      if (m_wayland != nullptr) {
        for (const auto& out : m_wayland->outputs()) {
          if (out.output == inst->output) {
            output = &out;
            break;
          }
        }
      }
      std::vector<std::string> candidates;
      const std::string dir = output != nullptr ? wallpaper::resolveWallpaperDirectory(wallpaper, *output, mode)
                                                : wallpaper::resolveGlobalWallpaperDirectory(wallpaper, mode);
      collectWallpaperCandidates(dir, candidates);
      if (candidates.empty()) {
        continue;
      }
      sawCandidates = true;
      const std::string currentPath = m_config->getWallpaperPath(inst->connectorName);
      const std::string picked = pick(std::move(candidates), currentPath, outputShuffleScope(inst->connectorName), dir);
      if (picked.empty() || picked == currentPath) {
        continue;
      }
      m_config->setWallpaperPath(inst->connectorName, picked);
      kLog.info("ipc set {} → {}", inst->connectorName, picked);
      anyChanged = true;
    }
  } else {
    std::vector<std::string> candidates;
    const std::string dir = wallpaper::resolveGlobalWallpaperDirectory(wallpaper, mode);
    collectWallpaperCandidates(dir, candidates);
    if (!candidates.empty()) {
      sawCandidates = true;
      const std::string currentDefault = m_config->getDefaultWallpaperPath();
      const std::string picked = pick(std::move(candidates), currentDefault, kGlobalShuffleScope, dir);
      if (!picked.empty() && picked != currentDefault) {
        for (const auto& inst : m_instances) {
          if (!inst->connectorName.empty()) {
            m_config->setWallpaperPath(inst->connectorName, picked);
          }
        }
        m_config->setWallpaperPath(std::nullopt, picked);
        kLog.info("ipc set all outputs → {}", picked);
        anyChanged = true;
      }
    }
  }

  if (anyChanged) {
    return SwitchOutcome::Changed;
  }
  return sawCandidates ? SwitchOutcome::NoChange : SwitchOutcome::Unavailable;
}

void Wallpaper::createInstance(const WaylandOutput& output) {
  auto wallpaperPath = shownPath(output.connectorName);
  kLog.info("creating on {} ({}), path={}", output.connectorName, output.description, wallpaperPath);

  auto instance = std::make_unique<WallpaperInstance>();
  instance->outputName = output.name;
  instance->output = output.output;
  instance->scale = output.scale;
  instance->connectorName = output.connectorName;
  instance->description = output.description;

  auto surfaceConfig = LayerSurfaceConfig{
      .nameSpace = "andromeda-wallpaper",
      .layer = LayerShellLayer::Background,
      .anchor = LayerShellAnchor::Top | LayerShellAnchor::Bottom | LayerShellAnchor::Left | LayerShellAnchor::Right,
      .width = 0,
      .height = 0,
      .exclusiveZone = -1,
  };

  instance->surface = std::make_unique<LayerSurface>(*m_wayland, std::move(surfaceConfig));
  instance->surface->setRenderContext(m_renderContext);
  instance->surface->setClickThrough(true);

  instance->sceneRoot = ui::node({});
  instance->sceneRoot->setAnimationManager(&instance->animations);
  auto fillNode = ui::box({});
  instance->fillNode = static_cast<Box*>(instance->sceneRoot->addChild(std::move(fillNode)));
  auto wallpaperNode = std::make_unique<WallpaperNode>();
  instance->wallpaperNode = static_cast<WallpaperNode*>(instance->sceneRoot->addChild(std::move(wallpaperNode)));
  instance->surface->setSceneRoot(instance->sceneRoot.get());

  auto* inst = instance.get();
  instance->surface->setConfigureCallback([this, inst, wallpaperPath](std::uint32_t width, std::uint32_t height) {
    const auto sw = static_cast<float>(width);
    const auto sh = static_cast<float>(height);
    inst->sceneRoot->setSize(sw, sh);
    inst->fillNode->setPosition(0.0F, 0.0F);
    inst->fillNode->setSize(sw, sh);
    inst->wallpaperNode->setPosition(0.0F, 0.0F);
    inst->wallpaperNode->setSize(sw, sh);

    refreshTextureCoverage(*inst);
    if (inst->currentPath.empty() && !wallpaperPath.empty()) {
      loadWallpaper(*inst, wallpaperPath);
    } else {
      updateRendererState(*inst);
    }
  });

  instance->surface->setAnimationManager(&instance->animations);

  instance->surface->setUpdateCallback([this, inst] { updateRendererState(*inst); });
  instance->surface->renderTarget().setIdleCallback([this, inst] { releaseIdleSource(*inst); });
  // A new scale redraws without a configure.
  instance->surface->setScaleChangedCallback([this, inst](float) { updateRendererState(*inst); });

  // Until the first image is decoded the surface would show an empty, black frame; at login that frame ends the
  // compositor's held greeter frame. The compositor drops its held frame after 3 s anyway.
  if (!wallpaperPath.empty()) {
    instance->surface->holdRender(true);
    instance->firstFrameTimeout.start(std::chrono::milliseconds(2500), [inst] { inst->surface->holdRender(false); });
  }

  if (!instance->surface->initialize(output.output)) {
    kLog.warn("failed to initialize surface for output {}", output.name);
    return;
  }

  m_instances.push_back(std::move(instance));
}

void Wallpaper::releaseInstanceTextures(WallpaperInstance& inst) {
  inst.currentImage.reset();
  inst.nextImage.reset();
  cancelLoading(inst);
  releaseFrozenFrame(inst);
  inst.leasedFiles.clear();
  removeSourceCopy(inst);
  const bool held = inst.sourceReleased || inst.sourceReturning;
  inst.sourceReleased = false;
  inst.sourceReturning = false;
  inst.returnFailed = false;
  inst.returnDeadline.stop();
  if (held && inst.surface != nullptr) {
    inst.surface->holdRender(false);
  }
}

void Wallpaper::releaseIdleSource(WallpaperInstance& instance) {
  const TextureHandle texture = instance.currentImage.texture();
  if (instance.transitioning
      || instance.frozenFrame != nullptr
      || !instance.loadingImage.empty()
      || !instance.nextImage.empty()
      || instance.currentSourceKind != WallpaperSourceKind::Image
      || !texture.valid()
      || instance.surface->redrawPending()) {
    return;
  }
  const auto leased = instance.leasedFiles.find(instance.currentPath);
  if (leased == instance.leasedFiles.end() || fileId(instance.currentPath) != leased->second) {
    // The file is gone or changed since: the texture stays.
    return;
  }
  std::error_code ec;
  if (instance.copyOf != leased->second || !std::filesystem::exists(instance.copyFile, ec)) {
    // A file whose copy failed keeps its texture.
    if (instance.copyFailedFor != leased->second) {
      copySource(instance, leased->second);
    }
    return;
  }
  instance.releasedLandscape = texture.sourceWidth > texture.sourceHeight;
  instance.releasedLuma = instance.currentImage.luma();
  instance.releasedWidth = texture.width;
  instance.releasedHeight = texture.height;
  instance.sourceReleased = true;
  instance.currentImage.reset();
  // No redraw may draw the surface without the image: every one comes back through returnSource().
  instance.surface->holdRender(true);
}

void Wallpaper::copySource(WallpaperInstance& instance, const WallpaperFileId& id) {
  const std::filesystem::path dir = sourceCopyDir();
  if (instance.copying || dir.empty()) {
    return;
  }
  instance.copying = true;

  const std::string source = instance.currentPath;
  const std::filesystem::path target =
      dir / (instance.connectorName + std::filesystem::path(source).extension().string());
  static std::uint64_t jobs = 0;
  std::filesystem::path partial = target;
  partial += std::format(".{}.part", ++jobs);
  // The completion runs even when its instance is gone, to delete what the job wrote.
  static const auto always = std::make_shared<int>(0);
  // On the blocking pool: a slow or stalled drive holds up only its own thread.
  BlockingPool::instance().run<std::error_code>(
      always,
      [source, partial] {
        std::error_code ec;
        if (FileUtils::createPrivateDirectories(partial.parent_path(), ec)
            && std::filesystem::copy_file(source, partial, ec)) {
          FileUtils::setPrivateFilePermissions(partial, ec);
        }
        return ec;
      },
      [this, inst = &instance, token = std::weak_ptr<void>(instance.copyToken), source, id, target,
       partial](std::error_code error) {
        if (token.expired()) {
          discardFile(partial);
          return;
        }
        inst->copying = false;
        const bool replaced = inst->currentPath != source;
        const bool wanted = !replaced && fileId(source) == id;
        if (!error && wanted) {
          std::filesystem::rename(partial, target, error);
        }
        if (error) {
          kLog.warn("failed to copy {}: {}", source, error.message());
          if (!replaced) {
            inst->copyFailedFor = id;
          }
        }
        if (!error && wanted) {
          inst->copyFile = target.string();
          inst->copyOf = id;
          releaseIdleSource(*inst);
          return;
        }
        discardFile(partial);
        // The picture that took its place may have waited for this job.
        if (replaced) {
          releaseIdleSource(*inst);
        }
      }
  );
}

void Wallpaper::returnSource(WallpaperInstance& instance) {
  if (!instance.sourceReleased || instance.sourceReturning) {
    return;
  }
  instance.sourceReturning = true;
  instance.returnFailed = false;
  instance.returnDeadline.start(std::chrono::milliseconds(2500), [this, inst = &instance] { abandonReturn(*inst); });
  const auto leased = instance.leasedFiles.find(instance.currentPath);
  const bool unchanged =
      leased != instance.leasedFiles.end() && fileId(instance.currentPath) == leased->second;
  leaseReleasedSource(instance, !unchanged);
}

void Wallpaper::leaseReleasedSource(WallpaperInstance& instance, bool fromCopy) {
  instance.returningFromCopy = fromCopy;
  instance.currentImage = leaseImage(instance, fromCopy ? instance.copyFile : instance.currentPath);
  if (instance.currentImage.texture().valid()) {
    finishReturn(instance);
  } else if (instance.currentImage.empty() || instance.currentImage.failed()) {
    failReturn(instance);
  }
}

void Wallpaper::failReturn(WallpaperInstance& instance) {
  instance.currentImage.reset();
  if (!instance.returningFromCopy) {
    leaseReleasedSource(instance, true);
    return;
  }
  abandonReturn(instance);
}

// The surface stays held on its last frame; a change that waits for the picture starts from the fill instead.
void Wallpaper::abandonReturn(WallpaperInstance& instance) {
  kLog.warn("failed to load {} again", instance.currentPath);
  instance.returnDeadline.stop();
  instance.currentImage.reset();
  instance.sourceReturning = false;
  instance.returnFailed = true;
  if (instance.resumePath.empty()) {
    return;
  }
  removeSourceCopy(instance);
  instance.returnFailed = false;
  instance.currentPath = kClearWallpaper;
  instance.currentSourceKind = WallpaperSourceKind::Color;
  instance.currentColor = rgba(0.0F, 0.0F, 0.0F, 0.0F);
  finishReturn(instance);
}

void Wallpaper::finishReturn(WallpaperInstance& instance) {
  instance.returnDeadline.stop();
  instance.sourceReleased = false;
  instance.sourceReturning = false;
  // The pin names the picture that came back, which after a failed pick is the copy's.
  if (instance.returningFromCopy && instance.copyOf.has_value()) {
    instance.leasedFiles[instance.currentPath] = *instance.copyOf;
  } else {
    confirmLeasedFile(instance, instance.currentPath);
  }
  // The node takes the new texture before anything can draw it.
  updateRendererState(instance);
  instance.surface->holdRender(false);
  if (!instance.resumePath.empty()) {
    loadWallpaper(instance, std::exchange(instance.resumePath, std::string{}));
  }
}

void Wallpaper::releaseFirstFrame(WallpaperInstance& instance) {
  instance.firstFrameTimeout.stop();
  if (!instance.sourceReleased && !instance.sourceReturning) {
    instance.surface->holdRender(false);
  }
}

void Wallpaper::cancelLoading(WallpaperInstance& instance) {
  instance.loadingImage.reset();
  instance.loadingPath.clear();
  instance.resumePath.clear();
}

SharedTextureCache::Lease Wallpaper::leaseImage(WallpaperInstance& instance, const std::string& path) {
  if (m_textureCache == nullptr) {
    return {};
  }
  return m_textureCache->acquire(
      SharedTextureRequest{.path = path, .coverage = textureCoverage(instance)},
      m_renderContext != nullptr ? &m_renderContext->backend() : nullptr,
      [this, inst = &instance] { onImageChanged(*inst); }
  );
}

TextureCoverage Wallpaper::textureCoverage(const WallpaperInstance& instance) const {
  if (m_wayland == nullptr || m_config == nullptr) {
    return {};
  }
  return wallpaperTextureCoverage(m_wayland->outputs(), instance.outputName, m_config->config().wallpaper.fillMode);
}

void Wallpaper::refreshTextureCoverage(WallpaperInstance& instance) {
  const TextureCoverage coverage = textureCoverage(instance);
  instance.currentImage.setCoverage(coverage);
  instance.nextImage.setCoverage(coverage);
  instance.loadingImage.setCoverage(coverage);
}

// ── Wallpaper loading & transitions ──────────────────────────────────────────

void Wallpaper::loadWallpaper(WallpaperInstance& instance, const std::string& path) {
  // Picking the picture that did not come back takes its file as it is now.
  if (instance.returnFailed && path == instance.currentPath) {
    if (const auto id = fileId(path); id.has_value()) {
      instance.leasedFiles[path] = *id;
    }
    returnSource(instance);
    return;
  }
  if (path == headingPath(instance)) {
    return;
  }
  if (redirectActiveTransition(instance, path) || (!instance.transitioning && path == instance.currentPath)) {
    cancelLoading(instance);
    return;
  }

  if (instance.sourceReleased) {
    // The change starts from the released picture: finishReturn() comes back here once that is settled.
    instance.resumePath = path;
    returnSource(instance);
    return;
  }

  Color color = rgba(0.0F, 0.0F, 0.0F, 1.0F);
  if (parseColorWallpaperPath(path, color)) {
    cancelLoading(instance);
    beginWallpaperChange(instance, path, WallpaperSourceKind::Color, {}, color);
    return;
  }

  std::erase_if(instance.leasedFiles, [&instance](const auto& leased) {
    return leased.first != instance.currentPath && leased.first != instance.pendingPath
        && leased.first != instance.loadingPath;
  });
  // The shown picture keeps the identity it was leased with: the cache hands its texture out again.
  if (path != instance.currentPath) {
    if (const auto id = fileId(path); id.has_value()) {
      instance.leasedFiles[path] = *id;
    } else {
      instance.leasedFiles.erase(path);
    }
  }
  SharedTextureCache::Lease image = leaseImage(instance, path);
  if (image.empty() || image.failed()) {
    kLog.warn("failed to load {}", path);
    releaseFirstFrame(instance);
    return;
  }
  if (!image.texture().valid()) {
    // Decoding off the main thread; what is on screen goes on until onImageChanged() starts the change.
    instance.loadingImage = std::move(image);
    instance.loadingPath = path;
    m_changed.emit();
    return;
  }

  confirmLeasedFile(instance, path);
  cancelLoading(instance);
  beginWallpaperChange(instance, path, WallpaperSourceKind::Image, std::move(image), color);
}

void Wallpaper::onImageChanged(WallpaperInstance& instance) {
  if (instance.sourceReturning) {
    if (instance.currentImage.failed()) {
      failReturn(instance);
    } else if (instance.currentImage.texture().valid()) {
      finishReturn(instance);
    }
    return;
  }
  if (!instance.loadingImage.empty()) {
    if (instance.loadingImage.failed()) {
      kLog.warn("failed to load {}", instance.loadingPath);
      cancelLoading(instance);
      releaseFirstFrame(instance);
    } else if (instance.loadingImage.texture().valid()) {
      confirmLeasedFile(instance, instance.loadingPath);
      SharedTextureCache::Lease image = std::move(instance.loadingImage);
      const std::string path = std::exchange(instance.loadingPath, std::string{});
      beginWallpaperChange(instance, path, WallpaperSourceKind::Image, std::move(image), rgba(0.0F, 0.0F, 0.0F, 1.0F));
      return;
    }
  }

  // The shown or incoming image was re-uploaded after a GPU reset.
  updateRendererState(instance);
  instance.surface->requestRedraw();
}

void Wallpaper::beginWallpaperChange(
    WallpaperInstance& instance, const std::string& path, WallpaperSourceKind kind, SharedTextureCache::Lease image,
    const Color& color
) {
  releaseFirstFrame(instance);
  if (instance.transitioning) {
    freezeTransition(instance);
  } else if (instance.currentPath.empty()) {
    const auto& wpConfig = m_config->config().wallpaper;
    if (wpConfig.transitionOnStartup && !wpConfig.transitions.empty() && !loginHandoff()) {
      instance.currentSourceKind = WallpaperSourceKind::Color;
      instance.currentImage.reset();
      instance.currentColor = rgba(0.0F, 0.0F, 0.0F, 0.0F);
      instance.nextSourceKind = kind;
      instance.nextImage = std::move(image);
      instance.nextColor = color;
      instance.pendingPath = path;
      startTransition(instance);
      return;
    }

    instance.currentSourceKind = kind;
    instance.currentImage = std::move(image);
    instance.currentColor = color;
    removeSourceCopy(instance);
    instance.currentPath = path;
    instance.pendingPath.clear();
    instance.transitionTime = 0.0F;
    instance.transitionDirection = WallpaperTransitionDirection::Forward;
    updateRendererState(instance);
    instance.surface->requestRedraw();
    m_changed.emit();
    return;
  }

  instance.nextSourceKind = kind;
  instance.nextImage = std::move(image);
  instance.nextColor = color;
  instance.pendingPath = path;
  startTransition(instance);
}

bool Wallpaper::redirectActiveTransition(WallpaperInstance& instance, const std::string& path) {
  const auto direction = instance.transitioning ? directionForPath(instance, path) : std::nullopt;
  if (!direction.has_value()) {
    return false;
  }
  if (instance.transitionDirection != *direction) {
    startTransitionAnimation(instance, instance.transitionTime, *direction);
  }
  return true;
}

void Wallpaper::freezeTransition(WallpaperInstance& instance) {
  if (const auto animId = std::exchange(instance.transitionAnimId, 0); animId != 0) {
    instance.animations.cancel(animId);
  }
  auto frame = std::make_unique<RenderTarget>();
  const TextureId texture =
      m_renderContext->renderStill(*frame, instance.surface->renderTarget(), *instance.sceneRoot);
  if (!texture) {
    kLog.warn("no frame to change {} from; its transition ends", instance.connectorName);
    settleTransition(instance);
    return;
  }
  const bool opaque = instance.shownOpaque;
  releaseFrozenFrame(instance);
  instance.frozenFrame = std::move(frame);
  instance.frozenTexture = texture;
  instance.frozenOpaque = opaque;
}

void Wallpaper::releaseFrozenFrame(WallpaperInstance& instance) {
  if (instance.frozenFrame == nullptr) {
    return;
  }
  (void)m_renderContext->backend().makeCurrentNoSurface();
  instance.frozenFrame.reset();
  instance.frozenTexture = {};
}

void Wallpaper::startTransition(WallpaperInstance& instance) {
  const auto& wpConfig = m_config->config().wallpaper;

  if (wpConfig.transitions.empty()) {
    instance.transitioning = true;
    instance.transitionDirection = WallpaperTransitionDirection::Forward;
    finishTransition(instance);
    return;
  }

  float aspectRatio = 1.777F;
  if (instance.surface->height() > 0) {
    aspectRatio = static_cast<float>(instance.surface->width()) / static_cast<float>(instance.surface->height());
  }

  const auto& transitions = wpConfig.transitions;
  const auto picked =
      transitions[static_cast<std::size_t>(std::floor(randomFloat(0.0F, static_cast<float>(transitions.size()))))];
  constexpr float kWallpaperEdgeSmoothness = 0.3F;
  instance.activeTransition = picked;
  instance.transitionParams = randomizeParams(picked, kWallpaperEdgeSmoothness, aspectRatio);
  startTransitionAnimation(instance, 0.0F, WallpaperTransitionDirection::Forward);
}

void Wallpaper::startTransitionAnimation(
    WallpaperInstance& instance, float fromTime, WallpaperTransitionDirection direction
) {
  if (const auto animId = std::exchange(instance.transitionAnimId, 0); animId != 0) {
    instance.animations.cancel(animId);
  }

  fromTime = std::clamp(fromTime, 0.0F, 1.0F);
  const float toTime = transitionTargetTime(direction);

  instance.transitioning = true;
  instance.transitionDirection = direction;
  setTransitionTime(instance, fromTime);

  constexpr float kWallpaperTransitionDurationMs = 1500.0F;
  const float durationMs = std::abs(toTime - fromTime) * kWallpaperTransitionDurationMs;
  if (durationMs <= 0.0F) {
    setTransitionTime(instance, toTime);
    finishTransition(instance);
    return;
  }

  auto* inst = &instance;
  // The transition runs on its own configured duration, decoupled from the global
  // motion system: animateTimer ignores both the animation-speed multiplier and the
  // animations-enabled toggle (disabling animations must not skip the crossfade).
  instance.transitionAnimId = instance.animations.animateTimer(
      fromTime, toTime, durationMs, Easing::Linear, [inst](float time) { setTransitionTime(*inst, time); },
      [this, inst] { finishTransition(*inst); }
  );

  updateRendererState(instance);
  instance.surface->requestRedraw();
  m_changed.emit();
}

void Wallpaper::finishTransition(WallpaperInstance& instance) {
  settleTransition(instance);
  updateRendererState(instance);
  instance.surface->requestRedraw();
  m_changed.emit();
}

void Wallpaper::settleTransition(WallpaperInstance& instance) {
  instance.transitionAnimId = 0;
  if (instance.transitionDirection == WallpaperTransitionDirection::Forward) {
    promotePendingWallpaper(instance);
  } else {
    discardPendingWallpaper(instance);
  }
  releaseFrozenFrame(instance);

  instance.transitionTime = 0.0F;
  instance.transitioning = false;
  instance.transitionDirection = WallpaperTransitionDirection::Forward;
}

void Wallpaper::promotePendingWallpaper(WallpaperInstance& instance) {
  instance.currentSourceKind = std::exchange(instance.nextSourceKind, WallpaperSourceKind::Image);
  instance.currentImage = std::move(instance.nextImage);
  removeSourceCopy(instance);
  instance.currentColor = std::exchange(instance.nextColor, defaultWallpaperColor());
  instance.currentPath = std::exchange(instance.pendingPath, std::string{});
}

void Wallpaper::discardPendingWallpaper(WallpaperInstance& instance) {
  instance.nextImage.reset();
  instance.nextSourceKind = WallpaperSourceKind::Image;
  instance.nextColor = defaultWallpaperColor();
  instance.pendingPath.clear();
}

Color Wallpaper::fillColorOf(const WallpaperInstance& instance) const {
  WaylandOutput output;
  output.name = instance.outputName;
  output.connectorName = instance.connectorName;
  output.description = instance.description;
  output.output = instance.output;
  output.scale = instance.scale;
  output.done = true;
  return resolveWallpaperFillColor(m_config->config().wallpaper, output);
}

ShownWallpaper Wallpaper::shownOn(const std::string& connector) const {
  ShownWallpaper shown;
  const auto it = std::ranges::find_if(m_instances, [&connector](const auto& instance) {
    return instance->connectorName == connector;
  });
  if (it == m_instances.end() || (*it)->surface == nullptr || m_config == nullptr || m_wayland == nullptr) {
    return shown;
  }
  const WallpaperInstance& instance = **it;
  shown.fillMode = m_config->config().wallpaper.fillMode;
  if (shown.fillMode == WallpaperFillMode::Span) {
    shown.span = computeWallpaperSpanParams(m_wayland->outputs(), instance.outputName);
  }
  const bool incoming = instance.transitioning;
  const WallpaperSourceKind kind = incoming ? instance.nextSourceKind : instance.currentSourceKind;
  if (kind == WallpaperSourceKind::Color) {
    shown.luma = colorLumaGrid(incoming ? instance.nextColor : instance.currentColor);
    return shown;
  }
  const SharedTextureCache::Lease& image = incoming ? instance.nextImage : instance.currentImage;
  const TextureHandle texture = image.texture();
  const bool held = !incoming && (instance.sourceReleased || instance.sourceReturning);
  shown.luma = lumaGridOnScreen(
      held ? instance.releasedLuma : image.luma(), held ? instance.releasedWidth : texture.width,
      held ? instance.releasedHeight : texture.height,
      {.width = static_cast<int>(instance.surface->width()),
       .height = static_cast<int>(instance.surface->height()),
       .fillMode = shown.fillMode,
       .fillColor = fillColorOf(instance),
       .span = shown.span}
  );
  if (!incoming && instance.loadingPath.empty()) {
    shown.picture = instance.currentPath;
  }
  return shown;
}

void Wallpaper::updateRendererState(WallpaperInstance& instance) {
  auto* wallpaperNode = instance.wallpaperNode;
  if (wallpaperNode == nullptr) {
    return;
  }
  // Every redraw comes through here first: a released image is asked for again, and nothing draws until it is back.
  returnSource(instance);
  if (instance.sourceReleased || instance.sourceReturning) {
    return;
  }

  const auto& wpConfig = m_config->config().wallpaper;
  const Color fillColor = fillColorOf(instance);

  if (instance.fillNode != nullptr) {
    instance.fillNode->setStyle(
        RoundedRectStyle{
            .fill = fillColor,
            .fillMode = FillMode::Solid,
        }
    );
  }
  const TextureHandle currentTexture = instance.currentImage.texture();
  const TextureHandle nextTexture = instance.nextImage.texture();
  const bool frozen = instance.frozenFrame != nullptr;
  if (instance.surface != nullptr) {
    const auto coversOpaquely =
        [&wpConfig](WallpaperSourceKind kind, const Color& color, const TextureHandle& texture) {
          if (kind == WallpaperSourceKind::Color) {
            return color.a >= 1.0F;
          }
          // Center and Fit leave the surface outside the image to the fill; the other modes cover all of it.
          const bool fillsSurface =
              wpConfig.fillMode != WallpaperFillMode::Center && wpConfig.fillMode != WallpaperFillMode::Fit;
          return fillsSurface && texture.opaque;
        };
    // The fill spans the whole surface beneath every source, so either it or every source drawn now must be opaque.
    const bool sourcesOpaque =
        (frozen ? instance.frozenOpaque
                : coversOpaquely(instance.currentSourceKind, instance.currentColor, currentTexture))
        && (!instance.transitioning || coversOpaquely(instance.nextSourceKind, instance.nextColor, nextTexture));
    instance.shownOpaque = fillColor.a >= 1.0F || sourcesOpaque;
    instance.surface->setOpaque(instance.shownOpaque);
  }
  wallpaperNode->setSources(
      frozen ? WallpaperSourceKind::Frame : instance.currentSourceKind,
      frozen ? instance.frozenTexture : currentTexture.id, instance.currentColor, instance.nextSourceKind,
      nextTexture.id, instance.nextColor, static_cast<float>(currentTexture.width), static_cast<float>(currentTexture.height),
      static_cast<float>(nextTexture.width), static_cast<float>(nextTexture.height)
  );
  wallpaperNode->setTransition(
      instance.activeTransition, transitionProgressForTime(instance.transitionTime), instance.transitionParams
  );
  wallpaperNode->setFillMode(wpConfig.fillMode);
  wallpaperNode->setFillColor(fillColor);

  if (wpConfig.fillMode == WallpaperFillMode::Span && m_wayland != nullptr) {
    wallpaperNode->setSpan(computeWallpaperSpanParams(m_wayland->outputs(), instance.outputName));
  } else {
    wallpaperNode->setSpan(WallpaperSpanParams{});
  }
}
