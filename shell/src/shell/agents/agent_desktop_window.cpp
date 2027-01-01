#include "shell/agents/agent_desktop_window.h"

#include "compositors/shell_wayland_connection.h"
#include "config/accessibility_settings.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "render/render_context.h"
#include "tokens/agents.h"
#include "ui/builders.h"
#include "ui/controls/image.h"
#include "ui/controls/window_buttons.h"

#include <algorithm>
#include <cmath>
#include <linux/input-event-codes.h>
#include <utility>
#include <xkbcommon/xkbcommon-keysyms.h>
#include <xkbcommon/xkbcommon.h>

namespace {
  constexpr Logger kLog("agents");
  const float& kHeaderHeight = Tokens::componentAgentsDesktopHeader;
  const float& kBarHeight = Tokens::componentAgentsDesktopBar;
  constexpr float kEdge = 2.0F;
  const float& kPictureWidth = Tokens::componentAgentsDesktopWidth;
  const float& kPictureHeight = Tokens::componentAgentsDesktopHeight;
  const float& kMinPictureWidth = Tokens::componentAgentsDesktopMinWidth;
  const float& kMinPictureHeight = Tokens::componentAgentsDesktopMinHeight;
  constexpr float kMostOfScreen = 0.9F;
  // The first eight modifiers of every keymap are Shift, Lock, Control and Mod1 to Mod5.
  constexpr std::uint32_t kShift = 1U << 0U;
  constexpr std::uint32_t kControl = 1U << 2U;
  constexpr std::uint32_t kSystemKey = 1U << 6U;
} // namespace

AgentDesktopWindow::AgentDesktopWindow(
    ShellWaylandConnection& wayland, ConfigService& config, RenderContext& renderContext, std::string agent,
    std::string name, Hooks hooks
)
    : m_wayland(wayland), m_config(config), m_renderContext(renderContext), m_agent(std::move(agent)),
      m_name(std::move(name)), m_hooks(std::move(hooks)),
      m_desktop({
          .changed =
              [this] {
                if (m_surface != nullptr) {
                  m_surface->requestUpdate();
                }
              },
          .lost = [this] { DeferredCall::callLaterIfAlive(m_alive, [this] { lost(); }); },
      }) {}

AgentDesktopWindow::~AgentDesktopWindow() { close(); }

float AgentDesktopWindow::uiScale() const { return std::max(0.1F, accessibilitySettings(m_config.config()).uiScale); }

bool AgentDesktopWindow::open(const std::string& display) {
  if (!m_wayland.hasXdgShell() || !m_desktop.connect(display)) {
    return false;
  }
  m_desktop.setKeymap(m_wayland.keymapText());
  m_surface = std::make_unique<ToplevelSurface>(m_wayland);
  m_surface->setRenderContext(&m_renderContext);
  m_surface->setClosedCallback([this] { handBack(); });
  m_surface->setConfigureCallback([this](std::uint32_t, std::uint32_t) { m_surface->requestLayout(); });
  m_surface->setPrepareFrameCallback([this](bool, bool needsLayout) { prepareFrame(needsLayout); });
  m_surface->setUpdateCallback([] {});

  const float scale = uiScale();
  const float chrome = (kHeaderHeight + kBarHeight) * scale + 2.0F * kEdge;
  const auto size = [chrome](float width, float height) {
    return std::pair{
        static_cast<std::uint32_t>(std::round(width + 2.0F * kEdge)),
        static_cast<std::uint32_t>(std::round(height + chrome))
    };
  };
  const auto [width, height] = size(kPictureWidth, kPictureHeight);
  const auto [minWidth, minHeight] = size(kMinPictureWidth, kMinPictureHeight);
  const ToplevelSurfaceConfig config{
      .width = width,
      .height = height,
      .minWidth = minWidth,
      .minHeight = minHeight,
      .title = i18n::tr("agents.desktop.title", "agent", m_name),
      .appId = "dev.andromeda.Agent",
      .frameChanged =
          [this](int radius) {
            m_radius = radius;
            onThemeChanged();
          },
      .sizeFromBounds =
          [size, chrome](std::uint32_t boundsWidth, std::uint32_t boundsHeight) {
            if (boundsWidth == 0 || boundsHeight == 0) {
              return std::pair<std::uint32_t, std::uint32_t>{};
            }
            const float fit = std::min(
                {1.0F, static_cast<float>(boundsWidth) * kMostOfScreen / kPictureWidth,
                 (static_cast<float>(boundsHeight) * kMostOfScreen - chrome) / kPictureHeight}
            );
            return size(
                std::max(kMinPictureWidth, kPictureWidth * fit), std::max(kMinPictureHeight, kPictureHeight * fit)
            );
          },
  };
  if (!m_surface->initialize(m_wayland.lastPointerOutput(), config)) {
    kLog.warn("failed to open the window of an agent's desktop");
    m_surface.reset();
    m_desktop.disconnect();
    return false;
  }
  m_surface->setStateCallback([this](const ToplevelState& state) { onState(state); });
  if (!m_surface->setCaptureSecure(true)) {
    kLog.warn("captures can show an agent's desktop: this compositor keeps no window out of them");
  }
  m_dispatcher.setCursorShapeCallback([this](std::uint32_t serial, CursorShape shape) {
    m_wayland.setCursorShape(serial, std::to_underlying(shape));
  });
  return true;
}

void AgentDesktopWindow::handBack() { endWith(&Hooks::handBack); }

void AgentDesktopWindow::lost() { endWith(&Hooks::lost); }

void AgentDesktopWindow::endWith(std::function<void()> Hooks::* hook) {
  close();
  const auto end = std::exchange(m_hooks.*hook, nullptr);
  m_hooks.handBack = nullptr;
  m_hooks.lost = nullptr;
  // Last: the owner can drop this window.
  if (end) {
    end();
  }
}

void AgentDesktopWindow::close() {
  if (m_surface == nullptr) {
    return;
  }
  m_desktop.releaseInput();
  hidePointer(false);
  m_renderContext.makeCurrent(m_surface->renderTarget());
  m_dispatcher.pointerLeave();
  m_dispatcher.setSceneRoot(nullptr);
  m_surface->setSceneRoot(nullptr);
  m_picture = nullptr;
  m_scene.reset();
  m_desktop.releaseTextures(m_surface->renderTarget().renderer().textureManager(), false);
  m_surface.reset();
  m_desktop.disconnect();
}

void AgentDesktopWindow::onState(const ToplevelState& state) {
  if (state.activated != m_active) {
    m_active = state.activated;
    m_activeChanged.emit(m_active);
    if (m_active) {
      onModifiers();
    } else {
      m_desktop.releaseInput();
    }
  }
  if (state.maximized != m_maximized) {
    m_maximized = state.maximized;
    onThemeChanged();
  }
}

void AgentDesktopWindow::onModifiers() {
  if (m_active) {
    m_desktop.setKeymap(m_wayland.keymapText());
    WaylandSeat::ModifierMasks masks = m_wayland.modifierMasks();
    masks.depressed &= ~kSystemKey;
    masks.latched &= ~kSystemKey;
    m_desktop.setModifiers(masks);
  }
}

void AgentDesktopWindow::onThemeChanged() {
  if (m_surface != nullptr) {
    m_rebuild = true;
    m_surface->requestLayout();
  }
}

void AgentDesktopWindow::onGraphicsReset() {
  if (m_surface != nullptr) {
    m_desktop.releaseTextures(m_surface->renderTarget().renderer().textureManager(), true);
    onThemeChanged();
  }
}

void AgentDesktopWindow::prepareFrame(bool needsLayout) {
  const auto width = static_cast<float>(m_surface->width());
  const auto height = static_cast<float>(m_surface->height());
  if (width <= 0.0F || height <= 0.0F) {
    return;
  }
  m_renderContext.makeCurrent(m_surface->renderTarget());
  Renderer& renderer = m_surface->renderTarget().renderer();
  // A press on the bar outlives a new scene only when that waits for its release.
  if (m_scene == nullptr || (m_rebuild && !m_pressedBar)) {
    m_rebuild = false;
    build(width, height);
    needsLayout = true;
  }
  if (needsLayout || m_scene->width() != width || m_scene->height() != height) {
    m_scene->setSize(width, height);
    m_body->setSize(width, height);
    m_scene->layout(renderer);
  }
  showPicture();
}

void AgentDesktopWindow::showPicture() {
  Renderer& renderer = m_surface->renderTarget().renderer();
  const TextureHandle picture = m_desktop.update(renderer.textureManager());
  if (!picture.valid()) {
    m_picture->clear(renderer);
    m_picture->setVisible(false);
    return;
  }
  const float fit = std::min(
      m_view->width() / static_cast<float>(picture.width), m_view->height() / static_cast<float>(picture.height)
  );
  const float width = static_cast<float>(picture.width) * fit;
  const float height = static_cast<float>(picture.height) * fit;
  m_picture->setExternalTexture(renderer, picture);
  m_picture->setPosition((m_view->width() - width) * 0.5F, (m_view->height() - height) * 0.5F);
  m_picture->setSize(width, height);
  m_picture->setVisible(true);
  m_picture->markPaintDirty();
}

void AgentDesktopWindow::build(float width, float height) {
  const float scale = uiScale();
  const auto words = [scale](std::string text, const Tokens::Type& type, FontWeight weight, ColorRole color) {
    return ui::label({
        .text = std::move(text),
        .fontSize = type.size * scale,
        .fontWeight = weight,
        .color = colorSpecFromRole(color),
        .maxLines = 1,
    });
  };
  auto buttons = std::make_unique<WindowButtons>(WindowButtons::Spec{
      .scale = scale,
      .ghost = true,
      .maximized = m_maximized,
      .active = m_active,
      .activeChanged = &m_activeChanged,
      .close = [this] { DeferredCall::callLaterIfAlive(m_alive, [this] { handBack(); }); },
      .minimize = [this] { m_surface->setMinimized(); },
      .maximize = [this] { m_surface->setMaximized(!m_maximized); },
  });
  auto header = ui::row({
      .out = &m_header,
      .align = FlexAlign::Center,
      .gap = Tokens::spaceP8 * scale,
      .paddingH = Tokens::spaceP12 * scale,
      .height = kHeaderHeight * scale,
  });
  auto title = words(
      i18n::tr("agents.desktop.title", "agent", m_name), Tokens::typeHeadline, FontWeight::SemiBold, ColorRole::Label1
  );
  title->setFlexGrow(1.0F);
  title->setTextAlign(TextAlign::Center);
  // As wide as the buttons, so the title is in the middle of the window.
  auto opposite = ui::row({.minWidth = WindowButtons::width(Style::windowButtonStyle(), 3, scale)});
  if (Style::windowButtonsLeft()) {
    header->addChild(std::move(buttons));
    header->addChild(std::move(title));
    header->addChild(std::move(opposite));
  } else {
    header->addChild(std::move(opposite));
    header->addChild(std::move(title));
    header->addChild(std::move(buttons));
  }

  auto view = ui::row({
      .out = &m_view,
      .fill = colorSpecFromRole(ColorRole::Fill1),
      .clipChildren = true,
      .flexGrow = 1.0F,
  });
  view->addChild(
      ui::image({
          .out = &m_picture,
          .fit = ImageFit::Stretch,
          .visible = false,
          .participatesInLayout = false,
      })
  );

  const auto button = [scale](ButtonVariant variant, std::string_view text, std::function<void()> run) {
    return ui::button({
        .text = i18n::tr(text),
        .fontSize = Tokens::typeBody.size * scale,
        .contentAlign = ButtonContentAlign::Center,
        .variant = variant,
        .minHeight = Tokens::sizeControlM * scale,
        .paddingV = 0.0F,
        .paddingH = Tokens::spaceP16 * scale,
        .radius = Tokens::sizeControlM * scale * 0.5F,
        .onClick = std::move(run),
    });
  };
  auto waits = words(
      i18n::tr("agents.desktop.waits", "agent", m_name), Tokens::typeFootnote, FontWeight::Medium, ColorRole::Label2
  );
  waits->setFlexGrow(1.0F);
  auto bar = ui::row(
      {.align = FlexAlign::Center,
       .gap = Tokens::spaceP8 * scale,
       .paddingH = Tokens::spaceP12 * scale,
       .height = kBarHeight * scale},
      ui::glyph({
          .glyph = "pointer-plus",
          .glyphSize = Tokens::sizeSymbol * scale,
          .color = colorSpecFromRole(ColorRole::AccentText),
      }),
      words(i18n::tr("agents.card.in-control"), Tokens::typeFootnote, FontWeight::Medium, ColorRole::Label1),
      std::move(waits), button(ButtonVariant::Default, "agents.card.stop", [this] { m_hooks.stop(); }),
      button(ButtonVariant::Primary, "agents.card.hand-back", [this] {
        DeferredCall::callLaterIfAlive(m_alive, [this] { handBack(); });
      })
  );

  auto body = ui::column(
      {.out = &m_body,
       .align = FlexAlign::Stretch,
       .padding = kEdge,
       .fill = colorSpecFromRole(ColorRole::SolidRegular),
       .radius = static_cast<float>(m_maximized ? 0 : m_radius),
       .border = colorSpecFromRole(ColorRole::Accent),
       .borderWidth = kEdge},
      std::move(header), std::move(view), std::move(bar)
  );
  m_dispatcher.setSceneRoot(nullptr);
  m_surface->setSceneRoot(nullptr);
  m_scene = std::make_unique<Node>();
  m_scene->setSize(width, height);
  m_scene->addChild(std::move(body));
  m_dispatcher.setSceneRoot(m_scene.get());
  m_surface->setSceneRoot(m_scene.get());
}

bool AgentDesktopWindow::overPicture(double x, double y) const {
  if (m_picture == nullptr || !m_picture->visible()) {
    return false;
  }
  float left = 0.0F;
  float top = 0.0F;
  Node::absolutePosition(m_picture, left, top);
  return x >= left && y >= top && x < left + m_picture->width() && y < top + m_picture->height();
}

bool AgentDesktopWindow::onPointerEvent(const PointerEvent& event) {
  if (m_surface == nullptr) {
    return false;
  }
  const bool onThis = event.surface != nullptr && event.surface == m_surface.get();
  if (!onThis && !m_inside) {
    return false;
  }
  const auto x = static_cast<float>(event.sx);
  const auto y = static_cast<float>(event.sy);
  const bool there = m_desktop.holdsButton() || (!m_pressedBar && overPicture(event.sx, event.sy));
  const auto move = [&] {
    float left = 0.0F;
    float top = 0.0F;
    Node::absolutePosition(m_picture, left, top);
    m_desktop.movePointer((event.sx - left) / m_picture->width(), (event.sy - top) / m_picture->height());
  };
  switch (event.type) {
  case PointerEvent::Type::Leave:
    m_inside = false;
    m_pressedBar = false;
    hidePointer(false);
    m_desktop.releaseButtons();
    m_dispatcher.pointerLeave();
    break;
  case PointerEvent::Type::Enter:
  case PointerEvent::Type::Motion:
    if (event.type == PointerEvent::Type::Enter) {
      m_inside = true;
      m_dispatcher.pointerEnter(x, y, event.serial);
    } else {
      m_dispatcher.pointerMotion(x, y, event.serial);
    }
    hidePointer(there);
    if (there) {
      move();
    }
    break;
  case PointerEvent::Type::Button:
    if (there) {
      onModifiers();
      move();
      m_desktop.button(event.button, event.pressed);
      break;
    }
    m_pressedBar = event.pressed;
    m_dispatcher.pointerMotion(x, y, event.serial);
    if (event.pressed
        && event.button == BTN_LEFT
        && y < kEdge + m_header->height()
        && m_dispatcher.hoveredArea() == nullptr) {
      m_pressedBar = false; // the compositor takes the pointer
      m_surface->beginMove(event.serial);
    } else {
      m_dispatcher.pointerButton(x, y, event.button, event.pressed, event.serial, event.time, event.touch);
    }
    break;
  case PointerEvent::Type::Axis:
    if (there) {
      onModifiers();
      m_desktop.scroll(event);
    }
    break;
  }
  if (m_surface != nullptr && m_scene != nullptr) {
    if (m_scene->layoutDirty() || (m_rebuild && !m_pressedBar)) {
      m_surface->requestLayout();
    } else if (m_scene->paintDirty()) {
      m_surface->requestRedraw();
    }
  }
  return true;
}

void AgentDesktopWindow::hidePointer(bool hidden) {
  // The flag of the connection is shared: only what this window hid comes back from here.
  if (hidden || m_hidesPointer) {
    m_hidesPointer = hidden;
    m_wayland.setCursorHidden(hidden);
  }
}

bool AgentDesktopWindow::onKey(const wl_surface* surface, std::uint32_t key, bool pressed) {
  if (m_surface == nullptr || surface == nullptr || surface != m_surface->wlSurface()) {
    return false;
  }
  // The system key stays with the user's own desktop.
  if (key != KEY_LEFTMETA && key != KEY_RIGHTMETA) {
    onModifiers();
    // Only a paste gives that desktop what the user copied: its apps can read all it is offered.
    if (pressed && pastes(key) && m_pasted != m_hooks.copies()) {
      m_pasted = m_hooks.copies();
      m_desktop.offerText(m_hooks.copied());
    }
    m_desktop.key(key, pressed);
  }
  return true;
}

bool AgentDesktopWindow::pastes(std::uint32_t key) const {
  if (key == KEY_PASTE) {
    return true;
  }
  const std::uint32_t held = m_wayland.modifierMasks().depressed;
  if (key == KEY_INSERT) {
    return (held & kShift) != 0;
  }
  if ((held & kControl) == 0) {
    return false;
  }
  const xkb_keysym_t letter = m_wayland.shortcutSym(key);
  return letter == XKB_KEY_v || (letter == XKB_KEY_NoSymbol && key == KEY_V);
}
