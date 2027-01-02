#include "shell/lockscreen/lock_editor.h"

#include "auth/pam_authenticator.h"
#include "config/accessibility_settings.h"
#include "config/config_service.h"
#include "config/locale_settings.h"
#include "config/shadow_settings.h"
#include "config/theme_settings.h"
#include "core/blocking_pool.h"
#include "core/deferred_call.h"
#include "core/files/wallpaper_library.h"
#include "core/input/cursor_shape.h"
#include "core/input/key_modifiers.h"
#include "core/log.h"
#include "core/ui_phase.h"
#include "dbus/accounts/account_files.h"
#include "design_tokens.h"
#include "i18n/i18n.h"
#include "lockscreen/lock_wallpaper.h"
#include "lockscreen/lock_wallpaper_selection.h"
#include "render/core/render_styles.h"
#include "render/render_context.h"
#include "render/scene/node.h"
#include "render/scene/rect_node.h"
#include "render/scene/wallpaper_node.h"
#include "shell/announcer.h"
#include "shell/auth/auth_clock.h"
#include "shell/auth/auth_layout.h"
#include "shell/auth/clock_style.h"
#include "shell/desktop/clock_model.h"
#include "shell/desktop/desktop_widget_factory.h"
#include "shell/desktop/widget_catalogue.h"
#include "shell/desktop_layer/edit/widget_edit_view.h"
#include "shell/editor/corner_button.h"
#include "shell/lockscreen/lock_screen.h"
#include "shell/lockscreen/lock_surface.h"
#include "shell/lockscreen/lock_thumbnail.h"
#include "shell/path_browse.h"
#include "time/time_format.h"
#include "tokens/editor.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/label.h"
#include "ui/controls/select_dropdown_popup.h"
#include "ui/dialogs/color_picker_dialog.h"
#include "ui/dialogs/file_dialog.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "wallpaper/wallpaper_choices.h"
#include "wallpaper/wallpaper_geometry.h"
#include "wallpaper/wallpaper_paths.h"
#include "wallpaper/wallpaper_settings.h"
#include "wayland/wayland_connection.h"
#include "wayland/wayland_seat.h"
#include "widgets/placed_widgets.h"
#include "widgets/widget_guides.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <linux/input-event-codes.h>
#include <system_error>
#include <utility>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace {

  constexpr Logger kLog("lock-editor");

  constexpr std::size_t kMaxUndo = 50;
  constexpr float kMaxDim = 0.6F;
  // The frame around the picked clock: its distance, corner and line.
  const float& kFrameGap = Tokens::componentEditorFrameGap;
  const float& kFrameRadius = Tokens::componentEditorFrameRadius;
  const float& kFrameLine = Tokens::componentEditorFrameLine;

  // The layouts by what stands in them, the default first; the last one is the other theme.
  constexpr std::array<const char*, 5> kLayouts{"picture", "centered", "glance", "split", "minimal"};
  constexpr const char* kRyoku = "ryoku";

  constexpr std::array<const char*, 3> kMaterials{"glass", "tint", "solid"};

  int indexOf(const auto& names, const std::string& value) {
    for (std::size_t i = 0; i < names.size(); ++i) {
      if (value == names[i]) {
        return static_cast<int>(i);
      }
    }
    return -1;
  }

  bool isMoving(const ClockStyle& style) { return style.morph || style.breatheWidth || style.caret; }

} // namespace

LockEditor::LockEditor() = default;
LockEditor::~LockEditor() { close(); }

void LockEditor::initialize(
    WaylandConnection& wayland, ConfigService* config, RenderContext* renderContext, SharedTextureCache* textureCache,
    LockScreen* lockScreen, const DesktopWidgetRuntimeServices& widgetServices
) {
  m_widgetFactory = std::make_unique<DesktopWidgetFactory>(widgetServices);
  m_wayland = &wayland;
  // Keys typed before the compositor hands the keyboard over are lost; tests wait for this line before typing.
  m_focusConnection = m_wayland->keyboardFocusChanged().connect([this](wl_surface* surface, bool entered) {
    if (entered && !m_focusReported && m_toolSurface != nullptr && surface == m_toolSurface->wlSurface()) {
      m_focusReported = true;
      kLog.info("keyboard focus");
    }
  });
  m_config = config;
  m_renderContext = renderContext;
  m_textureCache = textureCache;
  m_widgetLayout.initialize(renderContext, config, wayland);
  m_gallery = std::make_unique<WidgetGallery>(WidgetGallery::Host{
      .renderContext = *renderContext,
      .factory = [this] { return m_widgetFactory.get(); },
      .uiScale = [this] { return m_scale; },
      .shown = [this] {
        WidgetGallery::Shown shown;
        if (isOpen() && m_toolSurface != nullptr) {
          shown = {.target = &m_toolSurface->renderTarget(), .contentScale = m_toolSurface->renderTarget().contentScale()};
        }
        return shown;
      },
      .changed = [this] {
        if (m_toolSurface != nullptr) {
          m_toolSurface->requestLayout();
        }
      },
  });
  m_lockScreen = lockScreen;
  m_clockGlass.setOnReady([this] { refresh(); });
  m_clockPlacer.setOnReady([this] { refresh(); });
}

void LockEditor::onDepthMasksChanged() {
  m_clockPlacer.forget();
  m_clockGlass.forget();
  refresh();
}

// Deferred: the listener may start work that comes back into the editor's layout.
void LockEditor::reportDepthWallpaper(std::string path) {
  if (path == m_depthWallpaper) {
    return;
  }
  m_depthWallpaper = std::move(path);
  DeferredCall::callLaterIfAlive(m_alive, [this] {
    if (m_depthWallpaperChanged) {
      m_depthWallpaperChanged(m_depthWallpaper);
    }
  });
}

LockEditor::Draft LockEditor::savedDraft() const {
  Draft draft;
  draft.lock = lockscreenSettings(m_config->config());
  if (draft.lock.layout == "custom") {
    draft.lock.layout = "centered";
    draft.lock.placed = true;
  }
  draft.lock.clockStyle = std::string(clockStyleById(draft.lock.clockStyle).id);
  draft.lock.blurIntensity = std::clamp(draft.lock.blurIntensity, 0.0F, 1.0F);
  draft.lock.tintIntensity = std::clamp(draft.lock.tintIntensity, 0.0F, kMaxDim);
  draft.hour24 = formatIs24Hour(localeSettings(m_config->config()).timeFormat);
  const auto own = draft.lock.wallpaperOutputs.find(m_connector);
  draft.allDisplays = own == draft.lock.wallpaperOutputs.end() || own->second.empty();
  draft.picture = draft.allDisplays                      ? draft.lock.wallpaper
      : own->second == lock_wallpaper::kDesktop ? std::string{}
                                                         : own->second;
  if (draft.lock.placed) {
    draft.placed = placedWidgets(m_config->config().features.get<LockscreenWidgetsConfig>());
  }
  return draft;
}

void LockEditor::open(std::optional<editor::Tab> tab, bool fromDesktop) {
  if (isOpen() || m_wayland == nullptr || m_renderContext == nullptr || m_config == nullptr) {
    return;
  }
  const WaylandOutput* target = nullptr;
  const wl_output* pointerOutput = m_wayland->lastPointerOutput();
  for (const auto& output : m_wayland->outputs()) {
    if (!output.done || output.output == nullptr || !output.hasUsableGeometry()) {
      continue;
    }
    if (target == nullptr || output.output == pointerOutput) {
      target = &output;
    }
  }
  if (target == nullptr) {
    return;
  }
  m_connector = target->connectorName;
  m_outputName = target->name;
  m_width = static_cast<float>(target->effectiveLogicalWidth());
  m_height = static_cast<float>(target->effectiveLogicalHeight());
  m_scale = accessibilitySettings(m_config->config()).uiScale;

  m_draft = savedDraft();
  if (!fromDesktop || !m_left || *m_left != m_draft) {
    m_undo.clear();
    m_redo.clear();
  }
  m_left.reset();
  m_opened = m_draft;
  m_saveRefused = false;
  m_run.clear();
  m_tab = tab;
  m_allFonts = false;
  m_layouts = false;
  m_shelf = std::make_unique<editor::PictureShelf>(
      [this] {
        if (isOpen()) {
          refresh();
        }
      },
      editor::PictureShelf::Stills{
          .find = [](const std::string& file) { return lock_thumbnail::find(file); },
          .make = [](const std::string& file, std::function<void(std::string)> made) {
            lock_thumbnail::request(file, [file, made = std::move(made)] {
              const std::filesystem::path own = lock_thumbnail::cachePath(file);
              std::error_code error;
              made(std::filesystem::exists(own, error) ? own.string() : std::string{});
            });
          },
      }
  );
  m_slotState = {};
  // A drag held when the editor last closed would index the widgets loaded now.
  m_free.cancel();
  m_freeState = {};
  if (onText()) {
    m_freeState.selected = textAt();
  }
  m_stretchDrag = false;
  m_blurChanging = false;
  m_frameHover = false;
  m_previewDrawn = false;
  m_toolsDrawn = false;

  if (!createSurfaces(*target)) {
    kLog.warn("failed to open the lock screen editor on {}", m_connector);
    m_toolSurface.reset();
    m_surface.reset();
    return;
  }
  m_chrome = std::make_unique<editor::EditorChrome>(editor::EditorChrome::Host{
      .dispatcher = m_dispatcher,
      .animations = m_toolAnimations,
      .listener = *this,
      .redraw = [this] {
        if (m_toolSurface != nullptr) {
          m_toolSurface->requestLayout();
        }
      },
      .relayout = [this] {
        if (m_toolSurface != nullptr) {
          m_toolSurface->requestLayout();
        }
      },
  });
  m_chrome->setInPlace(fromDesktop);
  m_gallery->open(editor::Side::LockScreen);
  if (m_tab == editor::Tab::Pictures) {
    m_shelf->load(pictureFolder());
  }
  m_focusReported = false;
  startClock();
  kLog.info("opened on {}", m_connector);
  if (m_openChanged) {
    m_openChanged(true);
  }
}

bool LockEditor::createSurfaces(const WaylandOutput& output) {
  const auto config = [&output](const char* name, LayerShellKeyboard keyboard) {
    return LayerSurfaceConfig{
        .nameSpace = name,
        .layer = LayerShellLayer::Overlay,
        .anchor = LayerShellAnchor::Top | LayerShellAnchor::Bottom | LayerShellAnchor::Left | LayerShellAnchor::Right,
        .width = 0,
        .height = 0,
        // Over the bar and the dock: the preview has the lock screen's full geometry.
        .exclusiveZone = -1,
        .keyboard = keyboard,
        .defaultWidth = static_cast<std::uint32_t>(output.effectiveLogicalWidth()),
        .defaultHeight = static_cast<std::uint32_t>(output.effectiveLogicalHeight()),
    };
  };
  // An unplugged output or a compositor close ends the session; the close runs after the callback returns.
  const auto closed = [this] { DeferredCall::callLaterIfAlive(m_alive, [this] { close(); }); };
  m_surface = std::make_unique<LayerSurface>(*m_wayland, config("andromeda-lock-editor", LayerShellKeyboard::None));
  m_surface->setRenderContext(m_renderContext);
  m_surface->setAnimationManager(&m_animations);
  m_surface->setConfigureCallback([this](std::uint32_t, std::uint32_t) { m_surface->requestLayout(); });
  m_surface->setPrepareFrameCallback([this](bool needsUpdate, bool needsLayout) {
    prepareFrame(needsUpdate, needsLayout);
  });
  m_surface->setClosedCallback(closed);
  if (!m_surface->initialize(output.output)) {
    return false;
  }
  // Mapped after the preview, so above it.
  m_toolSurface =
      std::make_unique<LayerSurface>(*m_wayland, config("andromeda-lock-editor-tools", LayerShellKeyboard::Exclusive));
  m_toolSurface->setRenderContext(m_renderContext);
  m_toolSurface->setAnimationManager(&m_toolAnimations);
  m_toolSurface->setConfigureCallback([this](std::uint32_t, std::uint32_t) { m_toolSurface->requestLayout(); });
  m_toolSurface->setPrepareFrameCallback([this](bool, bool) { prepareTools(); });
  m_toolSurface->setClosedCallback(closed);
  m_dispatcher.setCursorShapeCallback([this](std::uint32_t serial, CursorShape shape) {
    m_wayland->setCursorShape(serial, std::to_underlying(shape));
  });
  m_dispatcher.setTextInputContext(m_toolSurface.get(), m_wayland->textInputService());
  m_selects = std::make_unique<SelectDropdownPopup>(*m_wayland, *m_renderContext);
  m_selects->setShadowConfig(shadowSettings(m_config->config()));
  m_selects->setParent(m_toolSurface.get(), m_wayland->outputId(output.output));
  m_glassChanged = Style::glassChanged().connect([this] {
    m_gallery->restyle();
    refresh();
  });
  return m_toolSurface->initialize(output.output);
}

// One layout at each minute (or second) boundary, as on the lock (LockSurface::startAndromedaClock).
void LockEditor::startClock() {
  const LockscreenConfig& lock = m_draft.lock;
  const AuthClockOptions options = lockClockOptions(lock, m_draft.hour24);
  const std::int64_t period =
      clockTicksSeconds(clockStyleById(lock.clockStyle), lock.clockSeconds, options.motion, options.axes) ? 1000 : 60000;
  const auto now = std::chrono::system_clock::now();
  const auto into = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % period;
  m_clockTimer.start(std::chrono::milliseconds(period - into + 5), [this] {
    if (m_surface != nullptr) {
      m_surface->requestLayout();
    }
    startClock();
  });
}

void LockEditor::close() {
  if (!isOpen()) {
    return;
  }
  m_clockTimer.stop();
  m_selects.reset();
  m_glassChanged = {};
  m_style.reset();
  m_styleGroup = nullptr;
  m_styleSpecs.reset();
  m_chrome.reset();
  m_dispatcher.setSceneRoot(nullptr);
  if (m_toolSurface != nullptr) {
    m_renderContext->makeCurrent(m_toolSurface->renderTarget());
    m_toolSurface->setSceneRoot(nullptr);
  }
  m_toolGrounds.clear();
  m_toolRoot.reset();
  m_toolAnimations.cancelAll();
  m_toolGlass = {};
  m_toolSurface.reset();
  m_gallery->close();

  m_animations.cancelAll();
  m_wallpaperLease.reset();
  m_sharpLease.reset();
  m_beforeLease.reset();
  m_pictureFade = 1.0F;
  m_pictureAnim = 0;
  m_dimShown.reset();
  m_dimAnim = 0;
  m_arrived = false;
  // The live widgets go first, while the scene that holds their nodes (and their GL context) is still alive.
  m_renderContext->makeCurrent(m_surface->renderTarget());
  m_clockGlass.setPlaced({});
  m_auth.dropClockInk();
  m_free.clear();
  m_surface->setBeforePresentCallback({});
  m_surface->setSceneRoot(nullptr);
  m_backdrop.reset();
  m_root.reset();
  m_background = nullptr;
  m_wallpaper = nullptr;
  m_dim = nullptr;
  m_themeNotice = nullptr;
  m_frame = nullptr;
  m_handle = nullptr;
  m_guides = {};
  m_guideX.reset();
  m_guideY.reset();
  m_moveDrag.reset();
  m_moved.reset();
  m_handSpot.reset();
  // A new surface may reuse the old wl_surface address; the sync must not take it for the same surface.
  m_clockGlass.reset();
  m_surface.reset();
  reportDepthWallpaper({});
  if (m_openChanged) {
    m_openChanged(false);
  }
  m_wallpaperPath.clear();
  m_blurredRequest = {};
  kLog.info("closed");
}

void LockEditor::prepareFrame(bool needsUpdate, bool needsLayout) {
  if (m_surface == nullptr || m_renderContext == nullptr) {
    return;
  }
  const auto width = static_cast<float>(m_surface->width());
  const auto height = static_cast<float>(m_surface->height());
  if (width <= 0.0F || height <= 0.0F) {
    return;
  }
  m_renderContext->makeCurrent(m_surface->renderTarget());
  const bool build = m_root == nullptr;
  if (build) {
    UiPhaseScope phase(UiPhase::Layout);
    buildScene(width, height);
  }
  if (build || needsUpdate || needsLayout) {
    UiPhaseScope phase(UiPhase::Layout);
    layoutScene(width, height);
  }
  if (m_arrived && !std::exchange(m_previewDrawn, true) && m_toolsDrawn && m_shown) {
    DeferredCall::callLaterIfAlive(m_alive, [this] { m_shown(); });
  }
}

void LockEditor::buildScene(float width, float height) {
  m_root = std::make_unique<Node>();
  m_backdrop = std::make_unique<AuthBackdrop>();
  m_root->setSize(width, height);
  m_root->setOpacity(0.0F);
  m_background = m_root->addChild(std::make_unique<Node>());
  m_wallpaper = static_cast<WallpaperNode*>(m_background->addChild(std::make_unique<WallpaperNode>()));
  const auto rect = [this](int z) {
    auto node = std::make_unique<RectNode>();
    node->setHitTestVisible(false);
    node->setZIndex(z);
    return static_cast<RectNode*>(m_root->addChild(std::move(node)));
  };
  auto dim = std::make_unique<RectNode>();
  dim->setHitTestVisible(false);
  dim->setZIndex(1);
  m_dim = static_cast<RectNode*>(m_background->addChild(std::move(dim)));
  // As on the lock, under the user's widgets.
  Node* clock = m_root->addChild(std::make_unique<Node>());
  clock->setZIndex(4);
  m_auth.build(*m_root, m_animations, clock);
  m_auth.setOnUnlockShown([this] {
    if (m_surface != nullptr) {
      m_clockGlass.fade(*m_surface, m_auth);
    }
  });
  auto notice = std::make_unique<Label>();
  notice->setFontWeight(FontWeight::Medium);
  m_themeNotice = static_cast<Label*>(m_root->addChild(std::move(notice)));
  m_themeNotice->setZIndex(5);
  m_cards.build(m_auth.restLayer());
  m_slots.build(*m_root);
  m_free.setFactory(m_widgetFactory.get(), &m_animations, &m_clockGlass, [this] { refresh(); });
  m_free.build(*m_root);
  m_guides = {rect(9), rect(9)};
  m_frame = rect(10);
  m_handle = m_root->addChild(std::make_unique<Node>());
  m_handle->setHitTestVisible(false);
  m_handle->setZIndex(10);
  m_handleScale = 0.0F;
  m_surface->setSceneRoot(m_root.get());
  m_surface->setBeforePresentCallback([this] { 
    return m_backdrop->present(*m_surface, m_auth.field(), m_clockGlass.cards());
  });
}

AuthLayout LockEditor::layout() const { return authLayoutFromName(m_draft.lock.layout); }

void LockEditor::applyWallpaper() {
  if (m_lockScreen == nullptr || m_textureCache == nullptr || m_wallpaper == nullptr) {
    return;
  }
  const auto& wallpaperConfig = wallpaperSettings(m_config->config());
  m_wallpaper->setFillMode(wallpaperConfig.fillMode);
  std::string path = m_draft.picture;
  if (const std::string live = path.starts_with("color:") ? std::string{} : lock_wallpaper::liveType(path); !live.empty()) {
    // A video or shader shows its still here, once there is one.
    path = m_shelf->stillOf(path);
  }
  // "Same as desktop" and a colour show the desktop image here (a colour fills the dim layer).
  if (path.empty() || path.starts_with("color:")) {
    path = wallpaperConfig.enabled ? wallpaperChoices(*m_config).getWallpaperPath(m_connector) : std::string{};
  }
  path = wallpaper_library::themed(path, isLightPalette());
  const WallpaperSpanParams span = wallpaperConfig.fillMode == WallpaperFillMode::Span
      ? computeWallpaperSpanParams(m_wayland->outputs(), m_outputName)
      : WallpaperSpanParams{};
  m_wallpaper->setSpan(span);
  const TextureCoverage coverage =
      wallpaperTextureCoverage(m_wayland->outputs(), m_outputName, wallpaperConfig.fillMode);
  bool changed = false;
  if (path != m_wallpaperPath) {
    m_wallpaperPath = path;
    changed = true;
    // Between two quick picks the one on the screen stays the one to fade from.
    if (auto& shown = m_showSharp ? m_sharpLease : m_wallpaperLease; shown.texture().valid() && m_pictureFade >= 1.0F) {
      m_beforeLease = std::move(shown);
      m_beforeSharp = m_showSharp;
    }
    m_sharpLease.reset();
    if (!path.empty()) {
      m_sharpLease = m_textureCache->acquire(
          SharedTextureRequest{.path = path, .coverage = coverage}, &m_renderContext->backend(), [this] { refresh(); }
      );
    }
  }
  m_shelf->showColoursOf(m_draft.picture.starts_with("color:") ? m_draft.picture : m_wallpaperPath);
  // The blurred picture, as the lock composes it.
  SharedTextureRequest blurred{
      .path = path,
      .coverage = coverage,
      .screen = lockBlurredScreen(
          static_cast<int>(m_wallpaper->width()), static_cast<int>(m_wallpaper->height()), wallpaperConfig.fillMode,
          m_wallpaper->fillColor(), span, m_draft.lock.blurIntensity
      ),
  };
  if (blurred != m_blurredRequest) {
    m_blurredRequest = blurred;
    m_wallpaperLease = m_textureCache->acquire(std::move(blurred), &m_renderContext->backend(), [this] { refresh(); });
  }
  m_restsSharp = m_draft.lock.theme != kRyoku
      && lock_wallpaper::liveType(m_draft.picture).empty()
      && lock_wallpaper::liveType(path).empty();
  m_showSharp = m_restsSharp && !(m_blurChanging && layout() != AuthLayout::Picture);
  const TextureHandle texture = (m_showSharp ? m_sharpLease : m_wallpaperLease).texture();
  if (changed && m_beforeLease.texture().valid()) {
    if (m_pictureAnim != 0) {
      m_animations.cancel(m_pictureAnim);
      m_pictureAnim = 0;
    }
    m_pictureFade = 0.0F;
  }
  const TextureHandle before = m_beforeLease.texture();
  m_wallpaper->setVisible(texture.valid() || before.valid());
  const auto kind = [](bool sharp) { return sharp ? WallpaperSourceKind::Image : WallpaperSourceKind::Frame; };
  const Color black = rgba(0.0F, 0.0F, 0.0F, 1.0F);
  if (before.valid()) {
    m_wallpaper->setSources(
        kind(m_beforeSharp), before.id, black, kind(m_showSharp), texture.valid() ? texture.id : before.id, black,
        static_cast<float>(before.width), static_cast<float>(before.height), static_cast<float>(texture.width),
        static_cast<float>(texture.height)
    );
    if (texture.valid() && m_pictureAnim == 0) {
      fadePicture();
    }
  } else if (texture.valid()) {
    m_wallpaper->setSources(
        kind(m_showSharp), texture.id, black, WallpaperSourceKind::Image, {}, black, static_cast<float>(texture.width),
        static_cast<float>(texture.height), 0.0F, 0.0F
    );
  }
  m_wallpaper->setTransition(WallpaperTransition::Fade, before.valid() ? m_pictureFade : 0.0F, {});
}

void LockEditor::fadePicture() {
  m_pictureAnim = m_animations.drive(
      0, m_pictureFade, 1.0F, Style::spring(Tokens::springFade),
      [this](float value) {
        m_pictureFade = std::clamp(value, 0.0F, 1.0F);
        m_wallpaper->setTransition(WallpaperTransition::Fade, m_pictureFade, {});
      },
      [this] {
        m_pictureAnim = 0;
        m_pictureFade = 1.0F;
        m_beforeLease.reset();
        refresh();
      },
      m_wallpaper
  );
}

void LockEditor::showDim() {
  m_dim->setStyle(RoundedRectStyle{
      .fill = rgba(0.0F, 0.0F, 0.0F, m_dimShown.value_or(m_dimWanted)), .fillMode = FillMode::Solid
  });
}

void LockEditor::layoutScene(float width, float height) {
  Renderer& renderer = m_surface->renderTarget().renderer();
  const auto& config = m_config->config();
  const float scale = accessibilitySettings(config).uiScale;
  const LockscreenConfig& lock = m_draft.lock;
  m_width = width;
  m_height = height;
  m_scale = scale;
  m_root->setSize(width, height);
  m_backdrop->sync(*m_wayland, *m_surface, *m_background);
  m_background->setSize(width, height);
  m_wallpaper->setPosition(0.0F, 0.0F);
  m_wallpaper->setSize(width, height);
  applyWallpaper();

  const TextureHandle shown = (m_showSharp ? m_sharpLease : m_wallpaperLease).texture();
  m_dim->setPosition(0.0F, 0.0F);
  m_dim->setSize(width, height);

  const bool ryoku = lock.theme == kRyoku;
  AuthColumn::State state;
  state.user = PamAuthenticator::currentUsername();
  state.login = state.user;
  state.avatarPath = accountPicturePath(state.user, std::getenv("HOME") != nullptr ? std::getenv("HOME") : "");
  state.placeholder = i18n::tr("lockscreen.password-placeholder");
  state.ownerMessage = lock.ownerMessage;
  const auto [gradientFrom, gradientTo] =
      m_lockScreen != nullptr ? m_lockScreen->clockGradient() : std::pair<std::uint32_t, std::uint32_t>{0, 0};
  const AuthClockOptions clockOptions = lockClockOptions(lock, m_draft.hour24);
  fillAuthClock(state, clockOptions, gradientFrom, gradientTo);
  // The greeting plays once when the editor opens (the scene and its column are built on open).
  fillAuthGreeting(state, lockGreetingOptions(lock, 1));
  fillAuthLogo(state, lockLogoOptions(lock, 0));
  AuthPlacementInput input{
      .layout = layout(),
      .sw = width,
      .sh = height,
      .scale = scale,
      // Minimal hides its chrome until the pointer moves; the preview always shows it.
      .pointerMoved = true,
      .greeting = !ryoku && !state.greetingText.empty(),
      .logo = !ryoku && state.logo,
  };
  input.clockSize = clockSizeFor(lock.clockSize);
  input.clockFill = clockFillsSpace(lock.clockSize);
  input.clockLines = std::max<int>(1, static_cast<int>(state.clockLines.size()));
  const bool widgets = !ryoku && m_tab == editor::Tab::Widgets;
  const bool rowLayout = input.layout == AuthLayout::Centered || input.layout == AuthLayout::Split;
  LockscreenConfig shownLock = lock;
  shownLock.widgets = shownWidgets();
  LockCards::Data cards = m_lockScreen != nullptr ? m_lockScreen->previewCards(shownLock) : LockCards::Data{};
  cards.preview = widgets;
  cards.rowSlots = widgets && rowLayout ? LockEditorSlots::kPlaces : 0;
  if (widgets) {
    loadSamples(cards);
  }
  m_cards.setData(std::move(cards));
  m_cards.fillPlacementInput(input);
  Color colour;
  const bool plain =
      m_draft.picture.starts_with("color:") && tryParseHexColor(std::string_view(m_draft.picture).substr(6), colour);
  const TextureHandle sharp = m_sharpLease.texture();
  const LumaGrid sharpLuma = plain
      ? colorLumaGrid(colour)
      : m_sharpLuma.of(
            m_sharpLease.luma(), sharp.width, sharp.height,
            {.width = static_cast<int>(width),
             .height = static_cast<int>(height),
             .fillMode = wallpaperSettings(config).fillMode,
             .fillColor = m_wallpaper->fillColor(),
             .span = m_wallpaper->spanParams()}
        );
  // The same rule as the lock's: depth over any still picture, sharp or blurred.
  ClockBackdrop backdrop;
  if (!ryoku
      && (shown.valid() || m_beforeLease.texture().valid())
      && !plain
      && lock_wallpaper::liveType(m_draft.picture).empty()
      && lock_wallpaper::liveType(m_wallpaperPath).empty()
      && !Style::reduceTransparency()) {
    backdrop = {
        .wallpaper = m_wallpaperPath,
        .view = {
            .screenWidth = width,
            .screenHeight = height,
            .fillMode = wallpaperSettings(config).fillMode,
            .span = m_wallpaper->spanParams()
        },
        .pixelScale = m_surface->effectiveBufferScale(),
    };
  }
  m_backdropShown = backdrop;
  const bool picture = !ryoku && input.layout == AuthLayout::Picture;
  // As on the lock: no place is looked for while the picture is still being read.
  const bool pictureComing = !plain && sharp.id == 0 && !m_sharpLease.empty() && !m_sharpLease.failed();
  const bool held = m_clockHold || (m_moveDrag && m_moveDrag->moved);
  if (picture && m_clockHold) {
    m_moved = heldSpot(*m_clockHold, input.clockSize * scale, m_clockHold->spot.x, m_clockHold->middle);
  }
  if (picture && held && m_moved) {
    m_handSpot.reset();
    input.spot = *m_moved;
  } else if (picture && !pictureComing) {
    input.spot = m_clockPlacer.spot(
        renderer, state, clockOptions,
        {.backdrop = backdrop,
         .luma = sharpLuma,
         .sw = width,
         .sh = height,
         .scale = scale,
         .size = input.clockSize * scale,
         .at = clockPlaceFor(lock.clockPlace),
         .depth = lock.clockDepth}
    );
    m_clockLook = {state.clockWeight, state.clockVariations};
    if (m_moved && !m_moveDrag && input.spot && !m_clockPlacer.looking()) {
      // Where it was let go, give or take what rounding moves it by: a second cut for a pixel would show.
      constexpr float kSame = 3.0F;
      if (std::abs(input.spot->x - m_moved->x) <= kSame && std::abs(input.spot->y - m_moved->y) <= kSame) {
        m_handSpot = m_moved;
      }
      m_moved.reset();
    }
    if (m_moved) {
      m_handSpot.reset();
      input.spot = *m_moved;
    } else if (m_handSpot && m_handPlace == lock.clockPlace && input.spot->size == m_handSpot->size) {
      input.spot->x = m_handSpot->x;
      input.spot->y = m_handSpot->y;
    }
  }
  const AuthPlacement place = placeAuth(input);
  // Glance previews the glance layer: the auth sheet stays closed until a key, as on the lock.
  m_auth.setUnlocking(false, true);
  m_auth.setState(std::move(state));
  m_auth.glanceLayer().setVisible(!ryoku);
  m_auth.setFieldGlass(m_backdrop->takesGlass());
  m_auth.layout(renderer, place, width, scale);
  // The account column sits at 55 % while editing; the editor never edits it.
  if (m_auth.columnLayer().visible() && m_auth.columnLayer().opacity() > 0.0F) {
    m_auth.columnLayer().setOpacity(0.55F);
  }
  m_cards.layout(renderer, place, scale);
  reportDepthWallpaper(backdrop.wallpaper);

  const float margin = Tokens::spaceP24 * scale;
  m_accountArea = accountArea(place, scale);
  m_accountArea = {
      m_accountArea.x - margin, m_accountArea.y - margin, m_accountArea.w + 2.0F * margin,
      m_accountArea.h + 2.0F * margin
  };
  m_freeState.active = widgets || m_freeState.selected >= 0;
  m_freeState.luma = sharpLuma;
  m_freeState.width = width;
  m_freeState.height = height;
  m_freeState.items = ryoku ? std::vector<LockEditorFree::Item>{} : m_draft.placed;
  // Before the glass is cut: its texts are glass where they are now.
  m_free.layout(renderer, m_freeState, scale);

  // As on the lock: the clock is whole over a blurred picture.
  m_clockGlass.setWhole(*m_wayland, *m_surface, m_auth, m_restsSharp && !m_showSharp && lock.blurIntensity > 0.0F);
  m_clockGlass.sync(
      *m_wayland, *m_surface, renderer, m_auth, backdrop,
      {.glass = m_backdrop->takesGlass(), .luma = sharpLuma, .width = width, .height = height}, !lock.clockDepth
  );
  m_auth.setClockWaiting(
      picture
      && !m_moved
      && !(m_handSpot && m_handPlace == lock.clockPlace)
      && (!input.spot || (input.spot->kind == ClockSpot::Kind::Behind && m_clockGlass.waiting()))
  );
  // As on the lock at rest, over the picture shown here.
  AuthDimSlots dimSlots = m_auth.dimSlots(scale);
  dimSlots.anywhere = lock.placed && std::ranges::any_of(m_draft.placed, [](const LockEditorFree::Item& item) {
    return item.type != desktop_clock::kWordsType;
  });
  dimSlots.restHint = dimSlots.restHint || (m_lockScreen != nullptr && m_lockScreen->hasUnlockMethod());
  const LumaGrid& luma = plain || m_showSharp ? sharpLuma : m_wallpaperLease.luma();
  const float tint = lock.tintIntensity;
  // Black stands for a picture that cannot be read.
  const bool none = !shown.valid()
      && !plain
      && (m_wallpaperPath.empty() || (m_showSharp ? m_sharpLease : m_wallpaperLease).failed());
  const bool coming = !shown.valid() && !plain && !none;
  const float dim = none ? 1.0F
      : coming           ? m_dimWanted
      : authBackdropDim(place.columnRests ? tint * 0.5F : tint, place, dimSlots, luma, width, height);
  if (!m_arrived && !coming) {
    // The desktop shows until there is a picture to draw, and goes under it.
    m_arrived = true;
    m_animations.drive(
        0, 0.0F, 1.0F, Style::spring(Tokens::springFade), [this](float value) { m_root->setOpacity(value); }, {},
        m_root.get()
    );
  }
  if (plain) {
    m_dimShown.reset();
    const float keep = 1.0F - dim;
    m_dim->setStyle(RoundedRectStyle{
        .fill = rgba(colour.r * keep, colour.g * keep, colour.b * keep, 1.0F), .fillMode = FillMode::Solid
    });
  } else if (!coming || m_dimShown.has_value()) {
    const bool first = !m_dimShown.has_value();
    if (std::exchange(m_dimWanted, dim) != dim || first) {
      m_dimAnim = m_animations.drive(
          m_dimAnim, m_dimShown.value_or(dim), dim, Style::spring(Tokens::springFade),
          [this](float value) {
            m_dimShown = std::clamp(value, 0.0F, 1.0F);
            showDim();
          },
          [this] { m_dimAnim = 0; }, m_dim
      );
      if (!m_dimShown) {
        m_dimShown = dim;
      }
    }
    showDim();
  }

  m_themeNotice->setVisible(ryoku);
  if (ryoku) {
    m_themeNotice->setText(i18n::tr("lockscreen.editor.ryoku-preview"));
    m_themeNotice->setFontSize(Tokens::typeTitle3.size * scale);
    m_themeNotice->setColor(rgba(1.0F, 1.0F, 1.0F, 0.96F));
    m_themeNotice->setMaxWidth(width - Tokens::spaceP64 * scale);
    m_themeNotice->measure(renderer);
    m_themeNotice->setPosition(
        std::round((width - m_themeNotice->width()) * 0.5F), std::round(height * 0.3F - m_themeNotice->height() * 0.5F)
    );
  }

  m_clockPx = place.clockSize / scale;
  layoutFrame(place, scale);

  m_slotState.active = widgets;
  m_slotState.places = LockCards::rowRect(place).empty() ? 0 : LockEditorSlots::kPlaces;
  m_slotState.placed = static_cast<int>(shownLock.widgets.size());
  m_slotState.bottom = place.layout == AuthLayout::Centered && !place.media.empty();
  std::vector<LockEditorSlots::Rect> placeRects;
  for (int i = 0; i < m_slotState.places; ++i) {
    placeRects.push_back(LockCards::widgetRect(place, static_cast<std::size_t>(i), scale));
  }
  m_slots.layout(renderer, m_slotState, placeRects, place.media, scale);
}

void LockEditor::showGuides(float scale) {
  const float thick = std::max(1.0F, std::round(scale));
  const auto show = [&](RectNode* line, const std::optional<float>& at, bool upright) {
    line->setVisible(at.has_value());
    if (at) {
      // One at the far edge of the screen still shows.
      const float from = std::clamp(std::round(*at), 0.0F, (upright ? m_width : m_height) - thick);
      line->setPosition(upright ? from : 0.0F, upright ? 0.0F : from);
      line->setSize(upright ? thick : m_width, upright ? m_height : thick);
      line->setStyle(RoundedRectStyle{.fill = rgba(1.0F, 1.0F, 1.0F, 0.4F)});
    }
  };
  show(m_guides[0], m_guideX, true);
  show(m_guides[1], m_guideY, false);
}

void LockEditor::layoutFrame(const AuthPlacement& place, float scale) {
  Renderer& renderer = m_surface->renderTarget().renderer();
  const bool clock = place.clock && m_draft.lock.theme != kRyoku;
  AuthRect block = clock ? m_auth.digitsBounds(renderer) : AuthRect{};
  if (clock && block.empty()) {
    // A dial or words: the block that the layout gives it.
    const float w = 3.0F * place.clockSize;
    block = {
        place.clockCentred ? place.clockX - w * 0.5F : place.clockX, place.clockY, w, place.clockHeight()
    };
  }
  if (!block.empty()) {
    m_clockMiddle = block.y + block.h * 0.5F - place.clockY;
    m_clockHalf = {block.w * 0.5F, block.h * 0.5F};
    m_dateHeight = place.date.h;
    m_clockSpot = {
        .kind = ClockSpot::Kind::Open,
        .x = block.x + block.w * 0.5F,
        .y = place.clockY,
        .size = place.clockSize,
        .dateX = place.date.empty() ? block.x + block.w * 0.5F : place.date.x + place.date.w * 0.5F,
        .dateY = place.date.empty() ? place.clockY : place.date.y,
        .dateGrey = place.dateDark ? 1.0F : 0.0F,
        .dateDetail = place.dateHalo > 0.0F ? 0.14F : 0.0F,
    };
  }
  if (!block.empty() && !place.date.empty()) {
    // The date is part of the clock: the frame goes round both.
    const float top = std::min(block.y, place.date.y);
    block.h = std::max(block.bottom(), place.date.bottom()) - top;
    block.y = top;
  }
  const float gap = kFrameGap * scale;
  m_frameRect = block.empty() ? AuthRect{}
                              : AuthRect{std::round(block.x - gap), std::round(block.y - gap),
                                         std::round(block.w + 2.0F * gap), std::round(block.h + 2.0F * gap)};
  const bool picked = m_tab == editor::Tab::Clock;
  const bool frame = !m_frameRect.empty() && (picked || m_frameHover);
  showGuides(scale);
  m_frame->setVisible(frame);
  m_handle->setVisible(frame && picked);
  m_handleRect = {};
  if (!frame) {
    return;
  }
  m_frame->setPosition(m_frameRect.x, m_frameRect.y);
  m_frame->setSize(m_frameRect.w, m_frameRect.h);
  m_frame->setStyle(RoundedRectStyle{
      .fill = rgba(0.0F, 0.0F, 0.0F, 0.0F),
      .border = rgba(1.0F, 1.0F, 1.0F, picked ? 0.92F : 0.5F),
      .radius = kFrameRadius * scale,
      .borderWidth = kFrameLine * scale,
  });
  if (picked) {
    const desktop_widgets::WidgetBox at = desktop_edit::cornerRects(
        {m_frameRect.x, m_frameRect.y, m_frameRect.w, m_frameRect.h}, 0.0F, m_width, m_height, Style::rtl(),
        desktop_edit::EditMetrics::at(scale)
    ).resize;
    if (std::exchange(m_handleScale, scale) != scale) {
      while (!m_handle->children().empty()) {
        (void)m_handle->removeChild(m_handle->children().back().get());
      }
      desktop_edit::drawCornerButton(
          *m_handle, renderer, desktop_edit::CornerButton::Resize, {0.0F, 0.0F, at.width, at.height}, scale, false
      );
    }
    m_handle->setPosition(std::round(at.x), std::round(at.y));
    const float hit = Tokens::sizeHitMin * scale;
    m_handleRect = {
        at.x + (at.width - hit) * 0.5F, at.y + (at.height - hit) * 0.5F, hit, hit
    };
  }
}

void LockEditor::prepareTools() {
  if (m_toolSurface == nullptr || m_chrome == nullptr || m_toolSurface->width() == 0 || m_toolSurface->height() == 0) {
    return;
  }
  m_renderContext->makeCurrent(m_toolSurface->renderTarget());
  UiPhaseScope phase(UiPhase::Layout);
  if (m_toolRoot == nullptr) {
    m_toolRoot = std::make_unique<Node>();
    m_toolRoot->setAnimationManager(&m_toolAnimations);
    m_toolRoot->setPopupContext(m_selects.get());
    m_chrome->build(*m_toolRoot);
    m_styleGroup = m_toolRoot->addChild(std::make_unique<Node>());
    m_dispatcher.setSceneRoot(m_toolRoot.get());
    m_toolSurface->setSceneRoot(m_toolRoot.get());
  }
  const auto width = static_cast<float>(m_toolSurface->width());
  const auto height = static_cast<float>(m_toolSurface->height());
  m_toolRoot->setSize(width, height);
  if (m_tab == editor::Tab::Widgets
      && std::ranges::any_of(m_gallery->offers(), [this](const desktop_edit::Offer& offer) {
           return m_gallery->still(offer.key()) == nullptr;
         })) {
    m_gallery->request();
  }
  m_chrome->setTools(tools());
  m_chrome->setAway(m_free.dragging() || m_stretchDrag || (m_moveDrag && m_moveDrag->moved));
  m_chrome->setClockAt(m_frameRect);
  std::optional<InputRect> keyboard;
  const auto output = std::ranges::find(m_wayland->outputs(), m_outputName, &WaylandOutput::name);
  if (m_keyboardPlace && output != m_wayland->outputs().end()) {
    keyboard = m_keyboardPlace(output->output);
  }
  m_chrome->layout(
      m_toolSurface->renderTarget().renderer(), {0.0F, 0.0F, width, height}, keyboard,
      accessibilitySettings(m_config->config()).uiScale
  );
  layoutStyle(m_toolSurface->renderTarget().renderer());
  std::vector<GlassCard> cards;
  m_chrome->addGlass(cards);
  if (m_style != nullptr && m_styleGroup->visible()) {
    const desktop_widgets::WidgetBox& box = *m_style->box();
    cards.push_back({
        .rect = {box.x, box.y, box.width, box.height},
        .radius = Style::scaledRadius(Tokens::radiusR20, m_scale),
        .node = m_styleGroup,
        .role = glass::Role::Panel,
        .shadow = true,
        .inkRoot = m_styleGroup,
    });
  }
  for (Node* old : m_toolGrounds) {
    (void)m_toolRoot->removeChild(old);
  }
  m_toolGrounds.clear();
  if (!m_toolSurface->setGlassCards(cards)) {
    // No compositor tint: each piece paints its own ground.
    std::size_t at = 0;
    for (const GlassCard& card : cards) {
      auto ground = ui::box({});
      ground->setPosition(card.rect.x, card.rect.y);
      ground->setSize(card.rect.width, card.rect.height);
      const auto* radius = std::get_if<float>(&card.radius);
      ground->setRadius(radius != nullptr ? *radius : card.rect.height * 0.5F);
      ground->setFill(colorSpecFromRole(ColorRole::SolidRegular));
      ground->setHitTestVisible(false);
      m_toolGrounds.push_back(ground.get());
      (void)m_toolRoot->insertChildAt(at++, std::move(ground));
    }
  }
  m_toolGlass.apply(*m_toolSurface, GlassSurface::Kind::Shape);
  m_dispatcher.syncPointerHover();
  if (!std::exchange(m_toolsDrawn, true) && m_previewDrawn && m_shown) {
    DeferredCall::callLaterIfAlive(m_alive, [this] { m_shown(); });
  }
}

// --- What the tools show ---------------------------------------------------------------------------------------------

Color LockEditor::accentInk() const { return rgbaHex(Tokens::schemeDark.accentText); }

Color LockEditor::pictureInk() const {
  const editor::PictureColours& inks = m_shelf->colours();
  const std::uint32_t from = m_lockScreen != nullptr ? m_lockScreen->clockGradient().first : 0;
  return from != 0 ? rgbaHex(from) : inks[1];
}

editor::EditorTools LockEditor::tools() const {
  editor::EditorTools tools{
      .side = editor::Side::LockScreen,
      .canUndo = !m_undo.empty(),
      .canRedo = !m_redo.empty(),
      .tab = m_tab,
      .allFonts = m_allFonts,
      .text = m_draft.lock.theme != kRyoku,
      .message = m_saveRefused ? i18n::tr("lockscreen.editor.save-refused") : std::string(),
      .widgets = editor::WidgetTools{},
  };
  if (m_tab == editor::Tab::Pictures) {
    tools.pictures = pictureTools();
  } else if (m_tab == editor::Tab::Looks) {
    tools.looks = lookTools();
  } else if (m_tab == editor::Tab::Clock) {
    tools.clock = clockTools();
  } else if (onText()) {
    tools.clock = textTools();
  } else if (m_tab == editor::Tab::Widgets) {
    tools.widgets = widgetTools();
  }
  return tools;
}

editor::PictureTools LockEditor::pictureTools() const {
  editor::PictureTools tools{
      .blur = m_draft.lock.blurIntensity,
      .dim = m_draft.lock.tintIntensity / kMaxDim,
  };
  if (m_wayland->outputs().size() > 1) {
    tools.scope = i18n::tr(m_draft.allDisplays ? "editor.pictures.all-displays" : "editor.pictures.this-display");
  }
  if (m_shelf->filter() == 0) {
    const auto& settings = wallpaperSettings(m_config->config());
    const std::string desktop = settings.enabled ? wallpaperChoices(*m_config).getWallpaperPath(m_connector) : std::string{};
    tools.tiles.push_back({
        .kind = editor::PictureTile::Kind::OtherSide,
        .name = i18n::tr("editor.pictures.same-as-desktop"),
        .image = desktop.starts_with("color:") ? std::string{} : desktop,
    });
    if (m_draft.picture.empty()) {
      tools.picked = 0;
    }
  }
  m_shelf->fill(tools, m_draft.picture);
  return tools;
}

const editor::LookShelf& LockEditor::looks() const {
  const float scale = std::max(m_scale, 0.1F);
  m_looks.show({
      .side = editor::Side::LockScreen,
      .kept = m_draft.lock.looks,
      .before = m_draft.lock.lookBefore,
      .colours = m_shelf->colours(),
      .screen = {m_width / scale, m_height / scale},
  });
  return m_looks;
}

editor::ScreenLook LockEditor::shownLook() const {
  std::vector<GridWidgetState> widgets;
  for (const LockEditorFree::Item& item : m_draft.placed) {
    widgets.push_back(item.saved(m_connector, m_width, m_height, m_scale));
  }
  editor::ScreenLook look = editor::lockScreenLook(m_draft.lock, m_draft.picture, std::move(widgets));
  if (layout() == AuthLayout::Picture && m_clockSpot.size > 0.0F && m_width > 0.0F && m_height > 0.0F) {
    look.drawn = editor::ScreenLook::Drawn{
        .size = m_clockSpot.size / m_height,
        .x = m_clockSpot.x / m_width,
        .y = (m_clockSpot.y + m_clockMiddle) / m_height,
        .weight = m_clockLook.first,
        .variations = m_clockLook.second,
    };
  }
  return look;
}

std::string LockEditor::shownPicture() const {
  return !m_draft.picture.empty()                    ? m_draft.picture
      : wallpaperSettings(m_config->config()).enabled ? wallpaperChoices(*m_config).getWallpaperPath(m_connector)
                                                      : std::string{};
}

editor::LookTools LockEditor::lookTools() const {
  const editor::PictureColours& inks = m_shelf->colours();
  editor::LookTools tools{.picture = m_wallpaperPath};
  if (m_draft.picture.starts_with("color:")) {
    tools.picture.clear();
    (void)tryParseHexColor(std::string_view(m_draft.picture).substr(6), tools.plain);
  }
  const std::uint32_t to = m_lockScreen != nullptr ? m_lockScreen->clockGradient().second : 0;
  const Color inkTo = to != 0 ? rgbaHex(to) : inks[2];
  const editor::ClockLook current = editor::lookOf(m_draft.lock);
  if (m_layouts) {
    constexpr std::array<float, 5> kTops{0.24F, 0.2F, 0.32F, 0.36F, 0.42F};
    for (std::size_t i = 0; i < kLayouts.size(); ++i) {
      editor::LookTile tile = editor::lookTile(
          i18n::tr(std::string("lockscreen.editor.layouts.") + kLayouts[i]), current, accentInk(), pictureInk(), inkTo
      );
      tile.top = kTops[i];
      tile.size = i == 0 ? 0.36F : 0.24F;
      tools.tiles.push_back(std::move(tile));
    }
    editor::LookTile other =
        editor::lookTile(i18n::tr("lockscreen.editor.themes.ryoku"), current, accentInk(), pictureInk(), inkTo);
    other.clock = {.glyph = "login-2"};
    tools.tiles.push_back(std::move(other));
    tools.picked = m_draft.lock.theme == kRyoku ? static_cast<int>(kLayouts.size()) : indexOf(kLayouts, m_draft.lock.layout);
  } else {
    tools.backdrop = m_backdropShown;
    const editor::LookShelf& shelf = looks();
    shelf.fill(tools, *m_gallery, accentInk(), pictureInk(), inkTo);
    tools.picked = shelf.worn(shownLook(), shownPicture());
    tools.keeps = true;
    tools.canKeep = tools.picked < 0
        || shelf.looks()[static_cast<std::size_t>(tools.picked)].kind == editor::LookShelf::Kind::Before;
  }
  tools.chips = {
      {.glyph = "layout", .name = i18n::tr("editor.looks.layout"), .on = m_layouts},
      {.glyph = "copy", .name = i18n::tr("editor.looks.same-as-desktop")},
  };
  return tools;
}

std::vector<LockEditor::ClockToggle> LockEditor::clockToggles() const {
  std::vector<ClockToggle> toggles{ClockToggle::Depth, ClockToggle::AutoSize};
  if (layout() == AuthLayout::Picture) {
    toggles.push_back(ClockToggle::AutoPlace);
  }
  if (clockStacks(clockStyleById(m_draft.lock.clockStyle))) {
    toggles.push_back(ClockToggle::Stacked);
  }
  toggles.insert(toggles.end(), {ClockToggle::Seconds, ClockToggle::Hour24});
  if (isMoving(clockStyleById(m_draft.lock.clockStyle))) {
    toggles.push_back(ClockToggle::Motion);
  }
  return toggles;
}

// Those of the picture, the run of two of them, and the clock's own where it is none of these.
std::vector<editor::Swatch> LockEditor::colours() const {
  const editor::PictureColours& inks = m_shelf->colours();
  std::vector<editor::Swatch> list;
  for (std::size_t i = 0; i < inks.size(); ++i) {
    list.push_back({
        .name = i == 0 ? i18n::tr("editor.clock.white")
                       : i18n::tr("editor.clock.picture-colour", "number", std::to_string(i)),
        .from = inks[i],
        .to = inks[i],
    });
  }
  const auto [from, to] =
      m_lockScreen != nullptr ? m_lockScreen->clockGradient() : std::pair<std::uint32_t, std::uint32_t>{0, 0};
  list.push_back({
      .name = i18n::tr("editor.clock.gradient"),
      .from = from != 0 ? rgbaHex(from) : inks[1],
      .to = to != 0 ? rgbaHex(to) : inks[4],
  });
  return list;
}

editor::ClockTools LockEditor::clockTools() const {
  const editor::PictureColours& inks = m_shelf->colours();
  const LockscreenConfig& lock = m_draft.lock;
  const ClockStyle& style = clockStyleById(lock.clockStyle);
  const ClockAxisValues values = editor::lookOf(lock).axes;
  const ClockFontAxes axes = clockFontAxes(style);
  editor::ClockTools tools{.font = editor::cardFontOf(style.id, values), .more = true};
  for (const editor::CardFont& font : editor::lockCardFonts()) {
    tools.fonts.push_back({
        .name = i18n::tr("editor.fonts." + std::string(font.name)),
        .sample = editor::sampleOf(clockStyleById(font.style), font.axes),
    });
  }
  if (m_allFonts) {
    for (const ClockStyle& each : clockStyles()) {
      if (&each == &style) {
        tools.allPicked = static_cast<int>(tools.all.size());
      }
      tools.all.push_back({.name = editor::styleName(each), .sample = editor::sampleOf(each, {})});
    }
  }
  const auto set = [&tools](editor::ClockSlider slider, float min, float max, float value) {
    tools.sliders[std::to_underlying(slider)] = {.min = min, .max = max, .value = std::clamp(value, min, max)};
  };
  if (axes.weight() && !style.live) {
    set(editor::ClockSlider::Weight, std::max(axes.weightMin, 100.0F), axes.weightMax,
        static_cast<float>(clockWeightFor(style, values, 30)));
  }
  // The width a style has without one of its own, from its axes text ("wdth=75,ROND=100").
  const auto own = [&style](std::string_view tag, float fallback) {
    return clockAxisIn(style.variations, tag, fallback);
  };
  if (axes.width()) {
    set(editor::ClockSlider::Width, axes.widthMin, axes.widthMax,
        lock.clockWidth > 0 ? static_cast<float>(lock.clockWidth) : own("wdth", 100.0F));
  }
  if (axes.round()) {
    set(editor::ClockSlider::Round, 0.0F, axes.roundMax,
        lock.clockRound >= 0 ? static_cast<float>(lock.clockRound) : own(axes.roundTag, 0.0F));
  }
  if (axes.slant()) {
    set(editor::ClockSlider::Slant, 0.0F, -axes.slantMin,
        lock.clockSlant != 0 ? static_cast<float>(std::abs(lock.clockSlant)) : std::abs(own("slnt", 0.0F)));
  }
  // Up to the height of the screen; the handle goes further.
  set(editor::ClockSlider::Size, static_cast<float>(kClockSizeMin),
      std::clamp(m_height / std::max(0.1F, m_scale), 200.0F, static_cast<float>(kClockSizeMax)),
      clockSizeFor(lock.clockSize) > 0.0F ? clockSizeFor(lock.clockSize) : m_clockPx);
  if (lock.clockMaterial == "glass") {
    set(editor::ClockSlider::Frost, 0.0F, 100.0F, static_cast<float>(lock.clockFrost));
  }
  for (const ClockToggle toggle : clockToggles()) {
    switch (toggle) {
    case ClockToggle::Depth:
      tools.toggles.push_back({.name = i18n::tr("editor.clock.depth"), .on = lock.clockDepth});
      break;
    case ClockToggle::Stacked:
      tools.toggles.push_back({.name = i18n::tr("editor.clock.stacked"), .on = lock.clockStacked});
      break;
    case ClockToggle::AutoSize:
      tools.toggles.push_back({.name = i18n::tr("editor.clock.auto-size"), .on = lock.clockSize.empty()});
      break;
    case ClockToggle::AutoPlace:
      tools.toggles.push_back(
          {.name = i18n::tr("editor.clock.auto-place"), .on = !clockPlaceFor(lock.clockPlace).has_value()}
      );
      break;
    case ClockToggle::Seconds:
      tools.toggles.push_back({.name = i18n::tr("editor.clock.seconds"), .on = lock.clockSeconds});
      break;
    case ClockToggle::Hour24:
      tools.toggles.push_back({.name = i18n::tr("editor.clock.hour24"), .on = m_draft.hour24});
      break;
    case ClockToggle::Motion:
      tools.toggles.push_back({.name = i18n::tr("editor.clock.motion"), .on = lock.clockMotion});
      break;
    }
  }
  tools.note = depthNote();
  for (const char* material : kMaterials) {
    tools.materials.push_back(i18n::tr(std::string("editor.clock.") + material));
  }
  tools.material = std::max(0, indexOf(kMaterials, lock.clockMaterial));
  tools.colours = colours();
  if (lock.clockColor == "white") {
    tools.colour = 0;
  } else if (lock.clockColor == "gradient") {
    tools.colour = static_cast<int>(tools.colours.size()) - 1;
  } else {
    for (std::size_t i = 1; i < inks.size(); ++i) {
      if (editor::colourText(inks[i]) == lock.clockColor) {
        tools.colour = static_cast<int>(i);
      }
    }
    if (tools.colour < 0) {
      const Color ink = editor::inkOf(lock.clockColor, accentInk(), pictureInk());
      tools.colour = static_cast<int>(tools.colours.size());
      tools.colours.push_back({.name = i18n::tr("editor.clock.own-colour"), .from = ink, .to = ink});
    }
  }
  tools.anyColour = true;
  return tools;
}

void LockEditor::loadSamples(const LockCards::Data& cards) {
  LockCards::Data samples = cards;
  samples.widgetIds.assign(LockCards::kWidgetKinds.begin(), LockCards::kWidgetKinds.end());
  samples.preview = true;
  LockCards sampler;
  sampler.setData(std::move(samples));
  std::vector<std::pair<std::string, std::string>> next = sampler.widgets();
  if (next != m_samples) {
    m_samples = std::move(next);
    m_toolSurface->requestLayout();
  }
}

editor::WidgetTools LockEditor::widgetTools() const {
  editor::WidgetTools tools;
  if (m_draft.lock.theme == kRyoku) {
    return tools;
  }
  const std::vector<std::string> placed = shownWidgets();
  for (std::size_t i = 0; i < rowKinds(); ++i) {
    const std::string kind(LockCards::kWidgetKinds[i]);
    tools.tiles.push_back({
        .value = i < m_samples.size() ? m_samples[i].first : std::string{},
        .glyph = {},
        .name = i18n::tr("lockscreen.widgets." + kind),
        .on = std::ranges::contains(placed, kind),
        .choice = true,
        .still = std::nullopt,
    });
  }
  const std::vector<float> widths = m_gallery->widths();
  for (std::size_t i = 0; i < m_gallery->offers().size(); ++i) {
    const desktop_edit::Offer& offer = m_gallery->offers()[i];
    const WidgetGallery::Still* still = m_gallery->still(offer.key());
    editor::WidgetTile tile{.value = {}, .glyph = {}, .name = offer.name, .still = editor::TileStill{.width = widths[i]}};
    if (still != nullptr && still->texture) {
      tile.still = {
          .texture = still->texture,
          .revision = still->revision,
          .width = still->width,
          .height = still->height,
          .ground = {still->body.x, still->body.y, still->body.width, still->body.height},
          .radius = still->radius,
      };
    } else if (still != nullptr) {
      tile.glyph = offer.entry->symbol.empty() ? "apps" : std::string(offer.entry->symbol);
    }
    tools.tiles.push_back(std::move(tile));
  }
  for (const desktop_edit::GalleryFilter filter : m_gallery->filters()) {
    if (filter == m_gallery->filter()) {
      tools.filter = static_cast<int>(tools.filters.size());
    }
    tools.filters.push_back(i18n::tr(desktop_edit::filterNameKey(filter)));
  }
  tools.query = m_gallery->query();
  tools.empty = i18n::tr("desktop-widgets.edit.no-results");
  if (layout() == AuthLayout::Centered) {
    tools.chips.push_back({
        .name = i18n::tr("editor.widgets.card", "name", i18n::tr("lockscreen.editor.bottom." + m_draft.lock.bottomSlot)),
    });
  }
  return tools;
}

// --- Changes ---------------------------------------------------------------------------------------------------------

void LockEditor::change(std::string_view run) {
  if (run.empty() || run != m_run) {
    m_clockHold.reset();
    m_undo.push_back(m_draft);
    if (m_undo.size() > kMaxUndo) {
      m_undo.erase(m_undo.begin());
    }
  }
  m_redo.clear();
  m_saveRefused = false;
  m_run = run;
  refresh();
}

void LockEditor::keepClockLook() {
  LockscreenConfig& lock = m_draft.lock;
  const ClockStyle& style = clockStyleById(lock.clockStyle);
  const AuthClockOptions options = lockClockOptions(lock, m_draft.hour24);
  const auto widths = clockWidths(style, options.axes);
  const auto shown = std::ranges::find_if(widths, [this](const ClockWidth& width) {
    return width.weight == m_clockLook.first && width.variations == m_clockLook.second;
  });
  if (shown == widths.end()) {
    return;
  }
  lock.clockWeight = shown->weight;
  lock.clockWidth = static_cast<int>(std::lround(clockAxisIn(shown->variations, "wdth", 100.0F)));
}

void LockEditor::holdClock(bool pin) {
  if (layout() != AuthLayout::Picture || m_clockSpot.size <= 0.0F || m_width <= 0.0F || m_height <= 0.0F) {
    return;
  }
  if (!m_clockHold) {
    keepClockLook();
    m_clockHold = clockNow();
  }
  if (pin && !clockPlaceFor(m_draft.lock.clockPlace)) {
    pinClock(m_clockHold->spot.x, m_clockHold->middle);
  }
}

void LockEditor::pinClock(float x, float middle) {
  const auto share = [](float at, float of) {
    return std::clamp(static_cast<int>(std::lround(at / of * 1000.0F)), 0, 1000);
  };
  m_draft.lock.clockPlace = clockPlaceText({.x = share(x, m_width), .y = share(middle, m_height)});
  m_handPlace = m_draft.lock.clockPlace;
}

LockEditor::ClockHold LockEditor::clockNow() const {
  return {
      .spot = m_clockSpot,
      .middle = m_clockSpot.y + m_clockMiddle,
      .half = m_clockHalf.second,
      .dateHeight = m_dateHeight,
  };
}

ClockSpot LockEditor::heldSpot(const ClockHold& hold, float size, float x, float middle) const {
  ClockSpot spot = hold.spot;
  spot.size = size > 0.0F ? std::floor(size) : hold.spot.size;
  const float grown = spot.size / hold.spot.size;
  spot.x = std::round(x);
  spot.y = std::round(middle - (hold.middle - hold.spot.y) * grown);
  // The date keeps its distance from the digits: above them, or below where the screen ends.
  const float gap = hold.spot.dateY < hold.middle
      ? hold.middle - hold.half - hold.spot.dateY - hold.dateHeight
      : hold.spot.dateY - hold.middle - hold.half;
  const float above = middle - hold.half * grown - gap - hold.dateHeight;
  const float below = middle + hold.half * grown + gap;
  const bool fitsBelow = below + hold.dateHeight <= m_height * kClockDateLowest;
  spot.dateX = std::round(x);
  spot.dateY = std::round(above < hold.dateHeight && fitsBelow ? below : above);
  return spot;
}

void LockEditor::settled() {
  m_run.clear();
  if (m_clockHold) {
    m_clockHold.reset();
    refresh();
  }
  if (std::exchange(m_blurChanging, false)) {
    refresh();
  }
  // A press that came back to where it began is no step.
  if (!m_undo.empty() && m_undo.back() == m_draft) {
    m_undo.pop_back();
    refresh();
  }
}

void LockEditor::restore(Draft draft) {
  m_free.cancel();
  m_saveRefused = false;
  const int picked = m_freeState.selected;
  const std::string id = picked >= 0 && picked < static_cast<int>(m_draft.placed.size())
      ? m_draft.placed[static_cast<std::size_t>(picked)].id
      : std::string{};
  m_draft = std::move(draft);
  // What was picked stays so while it is there.
  const auto same = std::ranges::find(m_draft.placed, id, &LockEditorFree::Item::id);
  m_freeState.selected = same != m_draft.placed.end() ? static_cast<int>(same - m_draft.placed.begin()) : -1;
  if (onText()) {
    m_freeState.selected = textAt();
  }
  m_run.clear();
  startClock();
  refresh();
}

void LockEditor::undoStep() {
  if (m_undo.empty()) {
    return;
  }
  Draft back = std::move(m_undo.back());
  m_undo.pop_back();
  m_redo.push_back(m_draft);
  restore(std::move(back));
}

void LockEditor::redoStep() {
  if (m_redo.empty()) {
    return;
  }
  Draft next = std::move(m_redo.back());
  m_redo.pop_back();
  m_undo.push_back(m_draft);
  restore(std::move(next));
}

void LockEditor::finishEditing() {
  if (!save()) {
    return;
  }
  // The press that ends it is still being handled.
  DeferredCall::callLaterIfAlive(m_alive, [this] { close(); });
}

void LockEditor::showSide(editor::Side side) {
  if (side == editor::Side::LockScreen || !m_showDesktop) {
    return;
  }
  if (!save()) {
    return;
  }
  m_left = savedDraft();
  DeferredCall::callLaterIfAlive(m_alive, [this] {
    if (isOpen() && m_showDesktop) {
      m_showDesktop(m_tab);
      refresh();
    }
  });
}

void LockEditor::showTab(std::optional<editor::Tab> tab) {
  m_tab = tab;
  m_allFonts = false;
  if (tab == editor::Tab::Text) {
    m_freeState.selected = textAt();
  } else if (tab != editor::Tab::Widgets) {
    m_freeState.selected = -1;
  }
  if (tab == editor::Tab::Pictures) {
    m_shelf->load(pictureFolder());
  }
  refresh();
}

std::string LockEditor::pictureFolder() const {
  if (!m_draft.lock.wallpaperDirectory.empty()) {
    return m_draft.lock.wallpaperDirectory;
  }
  const ThemeMode configured = shellThemeMode(themeSettings(m_config->config()));
  return wallpaper::resolveGlobalWallpaperDirectory(
      wallpaperSettings(m_config->config()),
      wallpaper::effectiveThemeMode(configured, configured == ThemeMode::Light)
  );
}

void LockEditor::pickPicture(std::size_t index) {
  const editor::PictureTools shown = pictureTools();
  if (index >= shown.tiles.size() || shown.tiles[index].value == m_draft.picture) {
    return;
  }
  change();
  m_draft.picture = shown.tiles[index].value;
}

void LockEditor::addPicture() {
  m_shelf->add(pictureFolder(), [this](std::string file) {
    if (isOpen()) {
      change();
      m_draft.picture = std::move(file);
    }
  });
}

void LockEditor::choosePictureFolder() {
  m_shelf->chooseFolder(m_draft.lock.wallpaperDirectory, [this](const std::filesystem::path& folder) {
    if (!isOpen()) {
      return;
    }
    const ThemeMode configured = shellThemeMode(themeSettings(m_config->config()));
    change();
    m_draft.lock.wallpaperDirectory = lock_wallpaper::directorySetting(
        m_config->config(), wallpaper::effectiveThemeMode(configured, configured == ThemeMode::Light), folder
    );
    m_shelf->load(pictureFolder());
  });
}

void LockEditor::filterPictures(std::size_t filter) {
  m_shelf->setFilter(filter);
  refresh();
}

void LockEditor::switchPictureScope() {
  change();
  m_draft.allDisplays = !m_draft.allDisplays;
}

void LockEditor::setBlur(float value) {
  change("blur");
  m_draft.lock.blurIntensity = std::clamp(value, 0.0F, 1.0F);
  m_blurChanging = true;
}

void LockEditor::setDim(float value) {
  change("dim");
  m_draft.lock.tintIntensity = std::clamp(value, 0.0F, 1.0F) * kMaxDim;
}

void LockEditor::pickLook(std::size_t index) {
  if (m_layouts) {
    change();
    if (index >= kLayouts.size()) {
      m_draft.lock.theme = kRyoku;
    } else {
      m_draft.lock.theme = "andromeda";
      m_draft.lock.layout = kLayouts[index];
    }
    return;
  }
  const editor::LookShelf& shelf = looks();
  if (index >= shelf.looks().size()) {
    return;
  }
  const editor::ScreenLook look = shelf.looks()[index].look;
  std::string before = shelf.beforeWith(shownLook(), shownPicture());
  change();
  editor::wear(look, m_draft.lock);
  m_draft.lock.lookBefore = std::move(before);
  if (look.holds == editor::ScreenLook::Holds::Screen) {
    m_draft.placed = placedWidgets({.widgets = editor::widgetsOf(look, m_connector)});
    m_freeState.selected = -1;
    if (look.picture && editor::pictureIsThere(*look.picture)) {
      m_draft.picture = *look.picture;
    }
  }
  startClock();
}

void LockEditor::keepLook() {
  editor::ScreenLook look = shownLook();
  look.picture = shownPicture();
  change();
  m_draft.lock.looks.push_back(editor::textOf(look));
}

void LockEditor::removeLook(std::size_t index) {
  const std::vector<editor::LookShelf::Shown>& shown = looks().looks();
  if (index >= shown.size() || shown[index].kind != editor::LookShelf::Kind::Kept
      || shown[index].index >= m_draft.lock.looks.size()) {
    return;
  }
  const auto at = static_cast<std::ptrdiff_t>(shown[index].index);
  change();
  m_draft.lock.looks.erase(m_draft.lock.looks.begin() + at);
}

void LockEditor::pressLookChip(std::size_t index) {
  if (index == 0) {
    m_layouts = !m_layouts;
    refresh();
  } else if (index == 1) {
    for (const GridWidgetState& widget : m_config->config().features.get<DesktopWidgetsConfig>().widgets) {
      if (widget.type == "clock" && widget.enabled && desktop_clock::drawsClock(widget.settings)) {
        change();
        editor::apply(editor::lookOf(desktop_clock::settingsFrom(widget.settings)), m_draft.lock);
        break;
      }
    }
    if (!m_draft.picture.empty()) {
      change("same-as-desktop");
      m_draft.picture.clear();
      m_run.clear();
    }
    startClock();
  }
}

void LockEditor::pickFont(std::size_t index, bool all) {
  if (onText()) {
    dressText([&](editor::WidgetSettings& settings) { editor::pickTextFont(settings, index); });
    return;
  }
  change();
  LockscreenConfig& lock = m_draft.lock;
  if (all) {
    if (index < clockStyles().size()) {
      lock.clockStyle = std::string(clockStyles()[index].id);
      // Axes belong to a font: a new one starts from its own values.
      lock.clockWeight = 0;
      lock.clockWidth = 0;
      lock.clockRound = -1;
      lock.clockSlant = 0;
    }
  } else if (index < editor::lockCardFonts().size()) {
    const editor::CardFont& font = editor::lockCardFonts()[index];
    lock.clockStyle = std::string(font.style);
    lock.clockWeight = font.axes.weight;
    lock.clockWidth = font.axes.width;
    lock.clockRound = font.axes.round;
    lock.clockSlant = font.axes.slant;
  }
  startClock();
}

void LockEditor::showAllFonts(bool shown) {
  m_allFonts = shown;
  refresh();
}

void LockEditor::setClockShape(float weight, float width) {
  if (onText()) {
    dressText(
        [&](editor::WidgetSettings& settings) {
          editor::setShape(desktop_clock::kWordsType, settings, weight, width);
        },
        "shape"
    );
    return;
  }
  change("shape");
  holdClock(false);
  const ClockFontAxes axes = clockFontAxes(clockStyleById(m_draft.lock.clockStyle));
  if (axes.weight()) {
    m_draft.lock.clockWeight = static_cast<int>(std::lround(weight));
  }
  if (axes.width()) {
    m_draft.lock.clockWidth = static_cast<int>(std::lround(width));
  }
}

void LockEditor::setClockSlider(editor::ClockSlider slider, float value) {
  const std::string run = std::format("slider-{}", std::to_underlying(slider));
  if (onText()) {
    dressText([&](editor::WidgetSettings& settings) { editor::setSlider(settings, slider, value); }, run);
    return;
  }
  change(run);
  if (slider != editor::ClockSlider::Frost) {
    holdClock(slider == editor::ClockSlider::Size);
  }
  LockscreenConfig& lock = m_draft.lock;
  const int whole = static_cast<int>(std::lround(value));
  switch (slider) {
  case editor::ClockSlider::Weight:
    lock.clockWeight = whole;
    break;
  case editor::ClockSlider::Width:
    lock.clockWidth = whole;
    break;
  case editor::ClockSlider::Round:
    lock.clockRound = whole;
    break;
  case editor::ClockSlider::Slant:
    lock.clockSlant = whole;
    break;
  case editor::ClockSlider::Size:
    lock.clockSize = std::to_string(std::clamp(whole, kClockSizeMin, kClockSizeMax));
    break;
  case editor::ClockSlider::Frost:
    lock.clockFrost = whole;
    break;
  case editor::ClockSlider::Spacing:
  case editor::ClockSlider::Tilt:
    break;
  }
}

void LockEditor::pressClockToggle(std::size_t index) {
  if (onText()) {
    dressText([](editor::WidgetSettings& settings) {
      settings.insert_or_assign(
          "behind", !desktop_clock::settingsFrom(desktop_clock::kWordsType, settings).behind
      );
    });
    return;
  }
  const std::vector<ClockToggle> toggles = clockToggles();
  if (index >= toggles.size()) {
    return;
  }
  change();
  switch (toggles[index]) {
  case ClockToggle::Depth:
    m_draft.lock.clockDepth = !m_draft.lock.clockDepth;
    break;
  case ClockToggle::Stacked:
    m_draft.lock.clockStacked = !m_draft.lock.clockStacked;
    break;
  case ClockToggle::AutoSize:
    m_draft.lock.clockSize =
        m_draft.lock.clockSize.empty()
        ? std::to_string(std::clamp(static_cast<int>(std::lround(m_clockPx)), kClockSizeMin, kClockSizeMax))
        : std::string{};
    break;
  case ClockToggle::AutoPlace:
    m_draft.lock.clockPlace = clockPlaceFor(m_draft.lock.clockPlace)
        ? std::string{}
        : clockPlaceText(
              {.x = static_cast<int>(std::lround(m_clockSpot.x / m_width * 1000.0F)),
               .y = static_cast<int>(std::lround((m_clockSpot.y + m_clockMiddle) / m_height * 1000.0F))}
          );
    break;
  case ClockToggle::Seconds:
    m_draft.lock.clockSeconds = !m_draft.lock.clockSeconds;
    break;
  case ClockToggle::Hour24:
    m_draft.hour24 = !m_draft.hour24;
    break;
  case ClockToggle::Motion:
    m_draft.lock.clockMotion = !m_draft.lock.clockMotion;
    break;
  }
  startClock();
}

void LockEditor::pickMaterial(std::size_t index) {
  if (onText()) {
    dressText([&](editor::WidgetSettings& settings) { editor::pickMaterial(settings, index); });
    return;
  }
  if (index < kMaterials.size()) {
    change();
    m_draft.lock.clockMaterial = kMaterials[index];
  }
}

void LockEditor::pickColour(std::size_t index) {
  const editor::PictureColours& inks = m_shelf->colours();
  if (onText()) {
    if (index < inks.size()) {
      dressText([&](editor::WidgetSettings& settings) { editor::pickColour(settings, inks, index); });
    }
    return;
  }
  if (index > inks.size()) {
    return;
  }
  change();
  LockscreenConfig& lock = m_draft.lock;
  lock.clockColor = index == 0 ? "white" : index == inks.size() ? "gradient" : editor::colourText(inks[index]);
  // Glass has the colours of the picture behind it; a colour of its own shows as a tint.
  if (index > 0 && lock.clockMaterial == "glass") {
    lock.clockMaterial = "tint";
  }
}

void LockEditor::chooseColour() {
  ColorPickerDialogOptions options{
      .initialColor = editor::inkOf(
          onText() ? desktop_clock::settingsFrom(desktop_clock::kWordsType, textSettings()).colour
                   : m_draft.lock.clockColor,
          accentInk(), pictureInk()
      ),
      .title = i18n::tr("editor.clock.any-colour"),
  };
  (void)ColorPickerDialog::open(
      std::move(options), [this, alive = std::weak_ptr<char>(m_alive)](std::optional<Color> colour) {
        if (alive.expired() || !isOpen() || !colour.has_value()) {
          return;
        }
        if (onText()) {
          dressText([&](editor::WidgetSettings& settings) { editor::setColour(settings, *colour); });
          return;
        }
        change();
        m_draft.lock.clockColor = editor::colourText(*colour);
        if (m_draft.lock.clockMaterial == "glass") {
          m_draft.lock.clockMaterial = "tint";
        }
      }
  );
}

std::vector<std::string> LockEditor::shownWidgets() const {
  return m_draft.lock.widgets.empty() && layout() == AuthLayout::Split && m_draft.lock.widgets == m_opened.lock.widgets
      ? std::vector<std::string>{"phone", "notifications"}
      : LockCards::widgetList(m_draft.lock.widgets);
}

std::size_t LockEditor::rowKinds() const {
  const bool row = layout() == AuthLayout::Centered || layout() == AuthLayout::Split;
  const bool first = m_gallery->filter() == desktop_edit::GalleryFilter::ForYou && m_gallery->query().empty();
  return row && first ? LockCards::kWidgetKinds.size() : 0;
}

void LockEditor::filterWidgets(std::size_t filter) {
  if (filter < m_gallery->filters().size()) {
    m_gallery->setFilter(m_gallery->filters()[filter]);
    refresh();
  }
}

void LockEditor::searchWidgets(const std::string& text) {
  m_gallery->setQuery(text);
  refresh();
}

void LockEditor::pickWidget(std::size_t index) {
  const std::size_t kinds = rowKinds();
  if (index < kinds) {
    std::vector<std::string> list = shownWidgets();
    const std::string kind(LockCards::kWidgetKinds[index]);
    change();
    if (std::erase(list, kind) == 0) {
      list.push_back(kind);
    }
    m_draft.lock.widgets = LockCards::widgetList(list);
    return;
  }
  if (index - kinds < m_gallery->offers().size()) {
    addPlaced(m_gallery->offers()[index - kinds]);
  }
}

void LockEditor::pressWidgetChip(std::size_t index) {
  if (layout() != AuthLayout::Centered || index != 0) {
    return;
  }
  change();
  const int now = std::max(0, indexOf(LockEditorSlots::kBottomNames, m_draft.lock.bottomSlot));
  m_draft.lock.bottomSlot =
      LockEditorSlots::kBottomNames[(static_cast<std::size_t>(now) + 1) % LockEditorSlots::kBottomNames.size()];
}

// --- Placed widgets --------------------------------------------------------------------------------------------------

std::vector<LockEditorFree::Item> LockEditor::placedWidgets(const LockscreenWidgetsConfig& config) const {
  std::vector<LockEditorFree::Item> items;
  for (const auto& [widget, screen, box] : m_widgetLayout.place(config)) {
    if (screen == m_connector) {
      items.push_back({widget.id, widget.type, {box.x, box.y, box.width, box.height}, widget.settings});
    }
  }
  return items;
}

void LockEditor::addPlaced(const desktop_edit::Offer& offer) {
  const float s = m_scale;
  const desktop_widgets::WidgetExtent size = desktop_widgets::extentOf(offer.size);
  const AuthRect middle{
      (m_width - size.width * s) * 0.5F, (m_height - size.height * s) * 0.5F, size.width * s, size.height * s
  };
  std::vector<AuthRect> taken = besides(std::nullopt);
  taken.push_back(m_frameRect);
  taken.push_back(m_accountArea);
  // The free place nearest to the middle of the screen; on a full screen it lies over the others, a step off each.
  const float margin = Tokens::spaceP24 * s;
  const float top = m_chrome->top().bottom() + margin;
  const float step = desktop_widgets::kFarStep * s;
  const int across = static_cast<int>(m_width * 0.5F / step);
  const int down = static_cast<int>(m_height * 0.5F / step);
  std::optional<AuthRect> placed;
  float nearest = 0.0F;
  for (int row = -down; row <= down; ++row) {
    for (int column = -across; column <= across; ++column) {
      const AuthRect at{
          middle.x + static_cast<float>(column) * step, middle.y + static_cast<float>(row) * step, middle.w, middle.h
      };
      const float far = std::hypot(at.x - middle.x, at.y - middle.y);
      const bool inside =
          at.x >= margin && at.right() <= m_width - margin && at.y >= top && at.bottom() <= m_height - margin;
      if (inside && (!placed || far < nearest)
          && std::ranges::none_of(taken, [&](const AuthRect& each) { return each.meets(at); })) {
        placed = at;
        nearest = far;
      }
    }
  }
  if (!placed) {
    const float off = static_cast<float>(m_draft.placed.size() % 8) * margin;
    placed = lock_free::kept({middle.x + off, middle.y + off, middle.w, middle.h}, field({}));
  }
  change();
  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  LockEditorFree::Item& added = m_draft.placed.emplace_back(
      LockEditorFree::Item{
          .id = std::format("lockscreen-widget-{:016x}", static_cast<std::uint64_t>(stamp)),
          .type = offer.type,
          .box = *placed,
          .settings = offer.newSettings(),
      }
  );
  if (desktop_clock::drawn(added.type, added.settings)) {
    fitText(added);
  } else {
    fitPlaced(added);
  }
  m_draft.lock.placed = true;
  m_freeState.selected = static_cast<int>(m_draft.placed.size()) - 1;
  // The tools fold: the new widget may stand where they are, and the arrow keys are its own now. A text is written.
  m_tab = added.type == desktop_clock::kWordsType ? std::optional(editor::Tab::Text) : std::nullopt;
  m_dispatcher.setFocus(nullptr);
}

void LockEditor::removePlaced(int index) {
  if (index < 0 || index >= static_cast<int>(m_draft.placed.size())) {
    return;
  }
  m_free.cancel();
  change();
  m_draft.placed.erase(m_draft.placed.begin() + index);
  m_freeState.selected = -1;
  m_freeState.hover = {};
}

void LockEditor::nudgePlaced(int dx, int dy, bool big, bool resize) {
  const int index = m_freeState.selected;
  if (index < 0 || index >= static_cast<int>(m_draft.placed.size())) {
    return;
  }
  const LockEditorFree::Item& item = m_draft.placed[static_cast<std::size_t>(index)];
  if (resize && item.type == desktop_clock::kWordsType) {
    const int more = (dx != 0 ? dx : dy) * (big ? 16 : 4);
    dressText(
        [&](editor::WidgetSettings& settings) {
          const float size = desktop_clock::settingsFrom(desktop_clock::kWordsType, settings).size;
          editor::setSlider(
              settings, editor::ClockSlider::Size,
              std::clamp(
                  size + static_cast<float>(more), static_cast<float>(Tokens::componentDesktopClockWordsMin),
                  static_cast<float>(Tokens::componentDesktopClockSizeMax)
              )
          );
        },
        "nudge"
    );
    return;
  }
  const AuthRect next = lock_free::nudged(item.box, dx, dy, big, resize, field({}));
  if (next != item.box) {
    change("nudge");
    LockEditorFree::Item& raised = m_draft.placed[raisePlaced(static_cast<std::size_t>(index))];
    raised.box = next;
    if (resize) {
      fitPlaced(raised);
    }
  }
}

std::size_t LockEditor::raisePlaced(std::size_t index) {
  auto& placed = m_draft.placed;
  std::rotate(
      placed.begin() + static_cast<std::ptrdiff_t>(index), placed.begin() + static_cast<std::ptrdiff_t>(index) + 1,
      placed.end()
  );
  m_freeState.selected = static_cast<int>(placed.size()) - 1;
  return placed.size() - 1;
}

AuthRect LockEditor::clockBlock() const {
  if (m_frameRect.empty()) {
    return {};
  }
  const auto [half, tall] = m_clockHalf;
  return {m_clockSpot.x - half, m_clockSpot.y + m_clockMiddle - tall, 2.0F * half, 2.0F * tall};
}

std::vector<AuthRect> LockEditor::besides(std::optional<std::size_t> index) const {
  std::vector<AuthRect> others;
  for (std::size_t i = 0; i < m_draft.placed.size(); ++i) {
    if (i != index) {
      others.push_back(m_draft.placed[i].box);
    }
  }
  if (const AuthRect clock = clockBlock(); index && !clock.empty()) {
    others.push_back(clock);
  }
  return others;
}

lock_free::Field LockEditor::field(const std::vector<AuthRect>& others) const {
  return {
      .width = m_width,
      .height = m_height,
      .scale = m_scale,
      .others = others,
      .loose = (m_wayland->keyboardModifiers() & KeyMod::Alt) != 0,
  };
}

void LockEditor::dragPlaced(float x, float y) {
  change("place");
  const std::size_t index = raisePlaced(static_cast<std::size_t>(m_free.dragIndex()));
  m_free.setDragIndex(static_cast<int>(index));
  m_freeState.hover = {m_free.resizing() ? LockEditorFree::Target::Resize : LockEditorFree::Target::Item,
                       static_cast<int>(index)};
  LockEditorFree::Item& item = m_draft.placed[index];
  if (m_free.resizing() && item.type == desktop_clock::kWordsType) {
    stretchText(item, x, y);
    return;
  }
  const std::vector<AuthRect> others = besides(index);
  const lock_free::Placed at = m_free.drag(x, y, field(others));
  item.box = at.box;
  if (m_free.resizing()) {
    fitPlaced(item);
  }
  m_guideX = at.x;
  m_guideY = at.y;
}

void LockEditor::fitPlaced(LockEditorFree::Item& item) {
  const auto [widget, screen, box] = m_widgetLayout.stretched(
      item.saved(m_connector, m_width, m_height, m_scale), m_connector,
      {item.box.x, item.box.y, item.box.w, item.box.h}
  );
  item.box = {box.x, box.y, box.width, box.height};
  item.settings = widget.settings;
}

// This output's lock widgets become the placed ones; other outputs, the login box and what is off keep theirs.
bool LockEditor::savePlaced() {
  LockscreenWidgetsConfig widgets = m_config->config().features.get<LockscreenWidgetsConfig>();
  std::vector<GridWidgetState> kept;
  const auto shownHere = m_widgetLayout.place(widgets);
  for (GridWidgetState& widget : widgets.widgets) {
    const bool mine = std::ranges::any_of(shownHere, [&](const desktop_widgets::PlacedWidget& placed) {
      return placed.screen == m_connector && placed.widget.id == widget.id;
    });
    if (!mine) {
      kept.push_back(std::move(widget));
    }
  }
  for (const LockEditorFree::Item& item : m_draft.placed) {
    if (item.type == desktop_clock::kWordsType
        && desktop_clock::settingsFrom(item.type, item.settings).text.find_first_not_of(" \n") == std::string::npos) {
      // Nothing was written.
      continue;
    }
    kept.push_back(item.saved(m_connector, m_width, m_height, m_scale));
  }
  widgets.widgets = std::move(kept);
  widgets.schemaVersion = kDesktopWidgetsSchemaVersion;
  widgets.enabled = std::ranges::any_of(widgets.widgets, [](const GridWidgetState& w) { return w.type != "login_box"; });
  return widgets::setLockscreenWidgetsState(*m_config, widgets);
}

bool LockEditor::save() {
  if (m_draft == m_opened) {
    return true;
  }
  const auto refused = [this](const char* what) {
    kLog.warn("the settings refused the {}: {}", what, m_config->lastMutationError());
    m_saveRefused = true;
    Announcer::instance().say(i18n::tr("lockscreen.editor.save-refused"), true);
    refresh();
    return false;
  };
  if (m_draft.placed != m_opened.placed && !savePlaced()) {
    return refused("lock screen widgets");
  }
  const LockscreenConfig& next = m_draft.lock;
  const LockscreenConfig lock = lockscreenSettings(m_config->config());
  std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>> changes;
  const auto change = [&changes](const char* key, const auto& value, const auto& now) {
    if (value != now) {
      if constexpr (std::is_same_v<std::decay_t<decltype(value)>, int>) {
        changes.push_back({{"lockscreen", key}, static_cast<std::int64_t>(value)});
      } else if constexpr (std::is_same_v<std::decay_t<decltype(value)>, float>) {
        changes.push_back({{"lockscreen", key}, static_cast<double>(value)});
      } else {
        changes.push_back({{"lockscreen", key}, value});
      }
    }
  };
  change("layout", next.layout, lock.layout);
  change("placed", next.placed && !m_draft.placed.empty(), lock.placed);
  change("theme", next.theme, lock.theme);
  change("clock_style", next.clockStyle, lock.clockStyle);
  change("clock_size", next.clockSize, lock.clockSize);
  change("clock_place", next.clockPlace, lock.clockPlace);
  // The 24-hour chip sets the system clock format, which the lock clock follows.
  if (const std::string& format = localeSettings(m_config->config()).timeFormat;
      m_draft.hour24 != formatIs24Hour(format)) {
    changes.push_back({{"shell", "time_format"}, formatWithHourCycle(format, m_draft.hour24)});
  }
  change("clock_seconds", next.clockSeconds, lock.clockSeconds);
  change("clock_stacked", next.clockStacked, lock.clockStacked);
  change("clock_depth", next.clockDepth, lock.clockDepth);
  change("clock_weight", next.clockWeight, lock.clockWeight);
  change("clock_width", next.clockWidth, lock.clockWidth);
  change("clock_round", next.clockRound, lock.clockRound);
  change("clock_slant", next.clockSlant, lock.clockSlant);
  change("clock_color", next.clockColor, lock.clockColor);
  change("clock_material", next.clockMaterial, lock.clockMaterial);
  change("clock_frost", next.clockFrost, lock.clockFrost);
  change("clock_motion", next.clockMotion, lock.clockMotion);
  change("looks", next.looks, lock.looks);
  change("look_before", next.lookBefore, lock.lookBefore);
  if (next.widgets != m_opened.lock.widgets) {
    change("widgets", next.widgets, lock.widgets);
  }
  change("bottom_slot", next.bottomSlot, lock.bottomSlot);
  // An untouched slider keeps the saved value.
  if (next.blurIntensity != m_opened.lock.blurIntensity) {
    change("blur_intensity", next.blurIntensity, lock.blurIntensity);
  }
  if (next.tintIntensity != m_opened.lock.tintIntensity) {
    change("tint_intensity", next.tintIntensity, lock.tintIntensity);
  }
  change("wallpaper_directory", next.wallpaperDirectory, lock.wallpaperDirectory);
  if (m_draft.picture != m_opened.picture || m_draft.allDisplays != m_opened.allDisplays) {
    const auto own = lock.wallpaperOutputs.find(m_connector);
    const std::string ownNow = own != lock.wallpaperOutputs.end() ? own->second : std::string{};
    if (m_draft.allDisplays) {
      change("wallpaper", m_draft.picture, lock.wallpaper);
      // An empty entry falls back to lockscreen.wallpaper.
      if (!ownNow.empty()) {
        changes.push_back({{"lockscreen", "wallpaper_outputs", m_connector}, std::string{}});
      }
    } else {
      // "Same as desktop" on one display needs its own value: an empty entry would show lockscreen.wallpaper.
      const std::string value = m_draft.picture.empty() ? std::string(lock_wallpaper::kDesktop) : m_draft.picture;
      if (value != ownNow) {
        changes.push_back({{"lockscreen", "wallpaper_outputs", m_connector}, value});
      }
    }
  }
  if (!changes.empty() && !m_config->setOverrides(changes)) {
    return refused("lock screen look");
  }
  m_opened = m_draft;
  m_saveRefused = false;
  return true;
}

void LockEditor::onKeyboardMoved() {
  if (m_toolSurface != nullptr) {
    m_toolSurface->requestLayout();
  }
}

void LockEditor::refresh() {
  if (m_surface != nullptr) {
    m_surface->requestLayout();
  }
  if (m_toolSurface != nullptr) {
    m_toolSurface->requestLayout();
  }
}

std::optional<LayerPopupParentContext> LockEditor::popupParentContextForSurface(Surface* surface) const {
  if (!isOpen() || surface == nullptr || surface != m_toolSurface.get()) {
    return std::nullopt;
  }
  return LayerPopupParentContext{
      .surface = surface,
      .output = m_wayland->outputForSurface(*surface),
      .width = static_cast<std::uint32_t>(m_width),
      .height = static_cast<std::uint32_t>(m_height),
  };
}

// --- Input -----------------------------------------------------------------------------------------------------------

bool LockEditor::onPointerEvent(const PointerEvent& event) {
  if (!isOpen()) {
    return false;
  }
  if (m_selects != nullptr && m_selects->isSelectDropdownOpen()) {
    if (m_selects->onPointerEvent(event)) {
      return true;
    }
    if (event.type == PointerEvent::Type::Button && event.pressed) {
      m_selects->closeSelectDropdown();
      return true;
    }
  }
  if (event.surface != nullptr && event.surface != m_toolSurface.get()) {
    return false;
  }
  if (m_toolRoot == nullptr || m_root == nullptr) {
    return true;
  }
  if (!toolsPointer(event)) {
    canvasPointer(event);
  }
  return true;
}

// Everything over the tools, and what a tool holds, is theirs.
bool LockEditor::toolsPointer(const PointerEvent& event) {
  const auto x = static_cast<float>(event.sx);
  const auto y = static_cast<float>(event.sy);
  const bool canvasHolds = m_stretchDrag || m_moveDrag || m_free.dragging();
  const bool over =
      !canvasHolds && (m_dispatcher.pointerCaptured() || m_chrome->covers(x, y) || styleCovers(x, y));
  switch (event.type) {
  case PointerEvent::Type::Enter:
    m_dispatcher.pointerEnter(x, y, event.serial);
    break;
  case PointerEvent::Type::Leave:
    m_dispatcher.pointerLeave();
    return false;
  case PointerEvent::Type::Motion:
    // Also the first motion past a tool, so that it hears that the pointer left it.
    m_dispatcher.pointerMotion(x, y, event.serial);
    break;
  case PointerEvent::Type::Button:
    if (over) {
      m_dispatcher.pointerButton(x, y, event.button, event.pressed, event.serial, event.time, event.touch);
    } else if (event.pressed) {
      m_dispatcher.setFocus(nullptr);
    }
    break;
  case PointerEvent::Type::Axis:
    if (over) {
      m_dispatcher.pointerAxis(
          x, y, event.axis, event.axisSource, event.axisValue, event.axisDiscrete, event.axisValue120, event.axisLines
      );
    }
    break;
  }
  if (m_toolSurface != nullptr && m_toolRoot != nullptr) {
    if (m_toolRoot->layoutDirty()) {
      m_toolSurface->requestLayout();
    } else if (m_toolRoot->paintDirty()) {
      m_toolSurface->requestRedraw();
    }
  }
  return over;
}

void LockEditor::canvasPointer(const PointerEvent& event) {
  const auto x = static_cast<float>(event.sx);
  const auto y = static_cast<float>(event.sy);
  const bool motion = event.type == PointerEvent::Type::Motion || event.type == PointerEvent::Type::Enter;
  const bool left = event.type == PointerEvent::Type::Button && event.button == BTN_LEFT;
  if (m_stretchDrag) {
    if (motion) {
      stretchClock(x, y);
    } else if (left && !event.pressed) {
      m_stretchDrag = false;
      settled();
      refresh();
    }
    return;
  }
  if (m_moveDrag) {
    constexpr float kFar = 4.0F;
    if (motion) {
      const float dx = x - m_moveDrag->x;
      const float dy = y - m_moveDrag->y;
      if (m_moveDrag->moved || std::hypot(dx, dy) > kFar * m_scale) {
        m_moveDrag->moved = true;
        m_wayland->setCursorShape(event.serial, std::to_underlying(CursorShape::Grabbing));
        moveClock(dx, dy, true);
      }
    } else if (left && !event.pressed) {
      const bool moved = m_moveDrag->moved;
      m_moveDrag.reset();
      m_guideX.reset();
      m_guideY.reset();
      if (moved) {
        settled();
      }
      refresh();
    }
    return;
  }
  if (m_free.dragging()) {
    if (motion && m_free.moved(x, y)) {
      dragPlaced(x, y);
    } else if (left && !event.pressed) {
      m_free.cancel();
      m_guideX.reset();
      m_guideY.reset();
      settled();
      refresh();
    }
    return;
  }
  if (event.type == PointerEvent::Type::Leave) {
    m_frameHover = false;
    m_slotState.hover = {};
    m_freeState.hover = {};
    refresh();
    return;
  }
  LockEditorFree::Hit placed = m_free.hitTest(x, y);
  // The boxes are drawn from the last frame: a box removed since then is gone.
  if (placed.index >= static_cast<int>(m_draft.placed.size())) {
    placed = {};
  }
  const LockEditorSlots::Hit slot =
      placed.target == LockEditorFree::Target::None ? m_slots.hitTest(x, y) : LockEditorSlots::Hit{};
  const bool free = placed.target == LockEditorFree::Target::None && slot.target == LockEditorSlots::Target::None;
  const bool handle = free && m_handleRect.contains(x, y);
  const bool clock = free && m_frameRect.contains(x, y);
  if (motion) {
    if (placed != m_freeState.hover || slot != m_slotState.hover || clock != m_frameHover) {
      m_freeState.hover = placed;
      m_slotState.hover = slot;
      m_frameHover = clock;
      m_surface->requestLayout();
    }
    const bool corner = handle || placed.target == LockEditorFree::Target::Resize;
    const bool movable = clock || placed.target == LockEditorFree::Target::Item;
    const CursorShape shape = corner ? CursorShape::NwseResize
        : movable                    ? CursorShape::Grab
        : !free                      ? CursorShape::Pointer
                                     : CursorShape::Default;
    m_wayland->setCursorShape(event.serial, std::to_underlying(shape));
    return;
  }
  if (!left || !event.pressed) {
    return;
  }
  if (handle) {
    m_stretchDrag = true;
    m_stretchFrom = std::hypot(x - m_clockSpot.x, y - m_clockSpot.y - m_clockMiddle);
    m_stretchBase = m_clockPx;
    refresh();
    return;
  }
  if (placed.target == LockEditorFree::Target::Remove) {
    removePlaced(placed.index);
    return;
  }
  if (placed.target != LockEditorFree::Target::None) {
    m_freeState.selected = placed.index;
    const LockEditorFree::Item& item = m_draft.placed[static_cast<std::size_t>(placed.index)];
    if (item.type == desktop_clock::kWordsType) {
      m_tab = editor::Tab::Text;
      m_allFonts = false;
    } else if (m_tab != editor::Tab::Widgets) {
      m_tab.reset();
    }
    m_textBase = desktop_clock::settingsFrom(item.type, item.settings).size;
    m_free.begin(m_freeState, placed.index, placed.target == LockEditorFree::Target::Resize, x, y);
    refresh();
    return;
  }
  if (slot.target == LockEditorSlots::Target::BottomSlot) {
    pressWidgetChip(0);
    return;
  }
  if (slot.target == LockEditorSlots::Target::Place) {
    // A widget there goes; an empty place takes the first kind that is not on the row yet.
    std::vector<std::string> list = shownWidgets();
    change();
    if (slot.index < static_cast<int>(list.size())) {
      list.erase(list.begin() + slot.index);
    } else if (const auto kind = std::ranges::find_if(
                   LockCards::kWidgetKinds, [&](std::string_view each) { return !std::ranges::contains(list, each); }
               );
               kind != LockCards::kWidgetKinds.end()) {
      list.emplace_back(*kind);
    }
    m_draft.lock.widgets = LockCards::widgetList(list);
    return;
  }
  m_freeState.selected = -1;
  if (clock) {
    m_moveDrag = ClockMove{.x = x, .y = y};
    m_moveFrom = clockNow();
    if (m_tab != editor::Tab::Clock) {
      showTab(editor::Tab::Clock);
    }
  } else if (m_tab.has_value()) {
    // Away from everything: the tools fold, and the lock screen shows whole.
    showTab(std::nullopt);
  }
  refresh();
}

void LockEditor::stretchClock(float x, float y) {
  if (m_stretchFrom < 1.0F || m_stretchBase <= 0.0F) {
    return;
  }
  const float now = std::hypot(x - m_clockSpot.x, y - m_clockSpot.y - m_clockMiddle);
  const float px = std::clamp(m_stretchBase * now / m_stretchFrom, static_cast<float>(kClockSizeMin), static_cast<float>(kClockSizeMax));
  const std::string size = std::to_string(static_cast<int>(std::lround(px)));
  if (size != m_draft.lock.clockSize) {
    change("stretch");
    holdClock(true);
    m_draft.lock.clockSize = size;
  }
}

void LockEditor::moveClock(float dx, float dy, bool snap) {
  if (m_width <= 0.0F || m_height <= 0.0F) {
    return;
  }
  change("move");
  LockscreenConfig& lock = m_draft.lock;
  if (layout() != AuthLayout::Picture) {
    lock.layout = "picture";
  }
  if (lock.clockSize.empty() || clockFillsSpace(lock.clockSize)) {
    // It keeps the size that it had where it was.
    lock.clockSize = std::to_string(std::clamp(static_cast<int>(std::lround(m_clockPx)), kClockSizeMin, kClockSizeMax));
  }
  const auto [half, tall] = m_clockHalf;
  const std::vector<AuthRect> others = besides(std::nullopt);
  lock_free::Field around = field(others);
  around.loose = around.loose || !snap;
  const lock_free::Placed at = lock_free::moved(
      {m_moveFrom.spot.x + dx - half, m_moveFrom.middle + dy - tall, 2.0F * half, 2.0F * tall}, around
  );
  m_guideX = at.x;
  m_guideY = at.y;
  const float x = at.box.x + half;
  const float middle = at.box.y + tall;
  keepClockLook();
  pinClock(x, middle);
  m_moved = heldSpot(m_moveFrom, 0.0F, x, middle);
  refresh();
}

std::string LockEditor::depthNote() const {
  const LockscreenConfig& lock = m_draft.lock;
  if (lock.theme == kRyoku || !lock.clockDepth) {
    return {};
  }
  return depthNoteOf(
      lock.clockMaterial == "glass", clockStyleById(lock.clockStyle).inkIsDigits(), m_clockGlass.answer()
  );
}

std::string LockEditor::depthNoteOf(bool glass, bool cuts, ClockDepth::Answer answer) const {
  if (m_draft.picture.starts_with("color:") || m_wallpaperPath.empty() || !m_depthStatus) {
    return {};
  }
  // A live wallpaper of our own brings what stands in front in it, for the glass that is cut in every frame.
  const bool art = wallpaper_library::isArt(m_wallpaperPath);
  if (!glass && (art || !cuts)) {
    return i18n::tr("desktop-widgets.style.depth-notes.glass");
  }
  if (Style::reduceTransparency()) {
    return i18n::tr("desktop-widgets.style.depth-notes.transparency");
  }
  const auto status = art ? std::optional(WallpaperDepth::Status::Ready) : m_depthStatus(m_wallpaperPath);
  const std::string_view note = depthNoteFor(status, answer);
  return note.empty() ? std::string{} : i18n::tr(note);
}

void LockEditor::onKeyboardEvent(const KeyboardEvent& event) {
  if (!isOpen() || m_toolRoot == nullptr) {
    return;
  }
  if (m_selects != nullptr && m_selects->isSelectDropdownOpen()) {
    m_selects->onKeyboardEvent(event);
    return;
  }
  const bool down = event.pressed && !event.preedit;
  const bool ctrl = (event.modifiers & KeyMod::Ctrl) != 0;
  const bool shift = (event.modifiers & KeyMod::Shift) != 0;
  if (down && event.sym == XKB_KEY_Escape) {
    if (m_allFonts) {
      showAllFonts(false);
    } else if (m_tab.has_value()) {
      showTab(std::nullopt);
      m_dispatcher.setFocus(nullptr);
    } else if (m_style != nullptr) {
      m_dispatcher.setFocus(nullptr);
      m_freeState.selected = -1;
      refresh();
    } else {
      close();
    }
    return;
  }
  if (down && (event.sym == XKB_KEY_Tab || event.sym == XKB_KEY_ISO_Left_Tab)) {
    const bool backwards = shift || event.sym == XKB_KEY_ISO_Left_Tab;
    if (m_style != nullptr) {
      m_style->cycleFocus(backwards);
      m_toolSurface->requestLayout();
      return;
    }
    if (!m_chrome->moveFocus(backwards)) {
      (void)m_chrome->moveFocus(backwards);
    }
    return;
  }
  if (down && ctrl && (event.sym == XKB_KEY_z || event.sym == XKB_KEY_Z || event.sym == XKB_KEY_y)) {
    if (shift || event.sym == XKB_KEY_Z || event.sym == XKB_KEY_y) {
      redoStep();
    } else {
      undoStep();
    }
    return;
  }
  if (m_chrome->focused() || (m_style != nullptr && m_style->focused())) {
    m_dispatcher.keyEvent(event.sym, event.utf32, event.modifiers, event.pressed, event.preedit);
    if (m_toolSurface != nullptr) {
      m_toolSurface->requestLayout();
    }
    return;
  }
  if (down && m_freeState.selected < 0 && m_tab == editor::Tab::Clock && !m_frameRect.empty()) {
    // The clock moves by the arrows as a widget does.
    const float step = (shift ? desktop_widgets::kFarStep : desktop_widgets::kArrowStep) * m_scale;
    const float dx = event.sym == XKB_KEY_Left ? -step : event.sym == XKB_KEY_Right ? step : 0.0F;
    const float dy = event.sym == XKB_KEY_Up ? -step : event.sym == XKB_KEY_Down ? step : 0.0F;
    if (dx != 0.0F || dy != 0.0F) {
      m_moveFrom = clockNow();
      moveClock(dx, dy, false);
    }
    return;
  }
  if (!down || m_freeState.selected < 0) {
    return;
  }
  // A picked widget: arrows move it, Ctrl+arrows size it, Delete takes it away.
  switch (event.sym) {
  case XKB_KEY_Left:
    nudgePlaced(-1, 0, shift, ctrl);
    break;
  case XKB_KEY_Right:
    nudgePlaced(1, 0, shift, ctrl);
    break;
  case XKB_KEY_Up:
    nudgePlaced(0, -1, shift, ctrl);
    break;
  case XKB_KEY_Down:
    nudgePlaced(0, 1, shift, ctrl);
    break;
  case XKB_KEY_Delete:
  case XKB_KEY_BackSpace:
    removePlaced(m_freeState.selected);
    break;
  default:
    break;
  }
}
