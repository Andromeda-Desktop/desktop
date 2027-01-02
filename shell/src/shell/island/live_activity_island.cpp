#include "shell/island/live_activity_island.h"

#include "shell/announcer.h"
#include "shell/notifications/quiet_menu.h"
#include "ui/controls/context_menu_popup.h"
#include "i18n/i18n.h"
#include "net/url_open.h"
#include "time/time_format.h"
#include "shell/panel/panel_manager.h"
#include "core/input/cursor_shape.h"

#include "config/config_service.h"
#include "config/config_types.h"
#include "config/locale_settings.h"
#include "config/shadow_settings.h"
#include "control_center/control_center_settings.h"
#include "core/deferred_call.h"
#include "dock/dock_settings.h"
#include "core/log.h"
#include "core/ui_phase.h"
#include "shell/island/island_date.h"
#include "calendar/calendar_service.h"
#include "clipboard/clipboard_service.h"
#include "dbus/mpris/mpris_art.h"
#include "shell/notifications/newest_lines.h"
#include "shell/notifications/notification_icon.h"
#include "shell/notifications/notification_reply_field.h"
#include "shell/osd/toast_overlay.h"
#include "platform/input_events.h"
#include "ui/controls/flex.h"
#include "ui/controls/glyph.h"
#include "ui/controls/input.h"
#include "dbus/mpris/mpris_service.h"
#include "render/core/texture_manager.h"
#include "notification/app_call.h"
#include "notification/notification_display_name.h"
#include "notification/notification_manager.h"
#include "notification/notification.h"
#include "notification/notification_kind.h"
#include "notification/notification_link.h"
#include "notification/verification_code.h"
#include "pipewire/pipewire_spectrum.h"
#include "shell/chrome_motion.h"
#include "shell/island/island_lane_layout.h"
#include "ui/controls/image.h"
#include "ui/surface_shadow.h"
#include "ui/controls/progress_bar.h"
#include "pipewire/pipewire_service.h"
#include "render/animation/motion_service.h"
#include "render/render_context.h"
#include "render/scene/accessible.h"
#include "render/scene/hover_tracker.h"
#include "shell/live_activity/live_place_view.h"
#include "render/scene/node.h"
#include "ui/builders.h"
#include "render/scene/input_area.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "wayland/dsk_surface_client.h"
#include "wayland/glass_surface.h"
#include "wayland/surface.h"
#include "wayland/wayland_connection.h"
#include "wayland/wayland_seat.h"
#include "tokens/bar.h"
#include "tokens/button.h"
#include "tokens/island.h"
#include "tokens/island_center.h"
#include "tokens/menu.h"
#include "tokens/notification.h"
#include "tokens/toast.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <ctime>
#include <format>
#include <limits>
#include <ranges>
#include <string>
#include <unistd.h>
#include <utility>

namespace {

  constexpr Logger kLog("live-activity");

  constexpr float kWidth = 440.0F;
  TOKENS_LIVE(kHeight, Tokens::componentIslandCenterLiveHeight);
  // Below this logical output width the island drops its progress bar, so it clears the bar's end island.
  constexpr std::int32_t kWideOutput = 1440;
  constexpr float kCompactWidth = 360.0F;
  // Narrowest live card.
  TOKENS_LIVE(kPadding, Tokens::componentIslandCenterLivePadding);
  TOKENS_LIVE(kIcon, Tokens::componentIslandCenterLiveLead);
  TOKENS_LIVE(kButton, Tokens::componentIslandCenterLiveLead);
  // M3: live activity progress -> full width, 4 high (rulebook 9.2)
  TOKENS_LIVE(kProgressHeight, Tokens::componentIslandCenterLevelHeight);
  // The expanded island is the scheme's thick glass: labels and fills are the scheme roles.
  ColorSpec liveLabel() { return colorSpecFromRole(ColorRole::Label1); }
  ColorSpec liveLabel2() { return colorSpecFromRole(ColorRole::Label2); }

  Button::ButtonPalette livePalette() {
    const Button::ButtonStateColors normal{.bg = colorSpecFromRole(ColorRole::Fill2), .border = clearColorSpec(), .label = liveLabel()};
    const Button::ButtonStateColors active{.bg = colorSpecFromRole(ColorRole::Fill3), .border = clearColorSpec(), .label = liveLabel()};
    return {.normal = normal, .hover = active, .pressed = active, .disabled = normal};
  }

  // A transport control that rests without a fill.
  Button::ButtonPalette ghostPalette() {
    Button::ButtonPalette palette = livePalette();
    palette.normal.bg = clearColorSpec();
    palette.disabled.bg = clearColorSpec();
    return palette;
  }

  Button::ButtonPalette accentPalette() {
    const Button::ButtonStateColors normal{
        .bg = colorSpecFromRole(ColorRole::Accent), .border = clearColorSpec(), .label = colorSpecFromRole(ColorRole::OnAccent)
    };
    const Button::ButtonStateColors active{
        .bg = colorSpecFromRole(ColorRole::Accent, 0.85F), .border = clearColorSpec(), .label = colorSpecFromRole(ColorRole::OnAccent)
    };
    return {.normal = normal, .hover = active, .pressed = active, .disabled = normal};
  }

  constexpr const float& kMeterHeight = Tokens::componentIslandCenterMeterHeight;
  constexpr const float& kMeterBar = Tokens::componentIslandCenterMeterBar;
  // The filled states of rulebook 9.5. The mixed fills are plain colours: set it again after a palette change.
  Button::ButtonPalette filledPalette(const Node* node, ColorRole role) {
    constexpr float kStateMix = 0.08F;
    const Color fill = colorForRole(role, 1.0F, node);
    const auto state = [](const ColorSpec& bg) {
      return Button::ButtonStateColors{.bg = bg, .border = clearColorSpec(), .label = colorSpecFromRole(ColorRole::OnAccent)};
    };
    const Button::ButtonStateColors normal = state(colorSpecFromRole(role));
    return {
        .normal = normal,
        .hover = state(fixedColorSpec(lerpColor(fill, rgba(1.0F, 1.0F, 1.0F, 1.0F), kStateMix))),
        .pressed = state(fixedColorSpec(lerpColor(fill, rgba(0.0F, 0.0F, 0.0F, 1.0F), kStateMix))),
        .disabled = normal,
    };
  }
  Button::ButtonPalette destructivePalette(const Node* node) { return filledPalette(node, ColorRole::Danger); }
  BannerRank bannerRank(const Notification& n) {
    if (n.category == "call" || n.category == "call.incoming") {
      return BannerRank::Call;
    }
    return n.urgency == Urgency::Critical || isShellAlarm(n) ? BannerRank::Urgent : BannerRank::Normal;
  }
  // How long a banner shows; 0: until the user acts. Only what is going on now and cannot wait stays: a call, a ringing
  // alarm, a nearly empty battery. The rest is in the notification center, whatever timeout its app asked for.
  std::int32_t bannerTimeout(const Notification& n) {
    if (n.timeout > 0) {
      return n.timeout;
    }
    const bool stays = bannerRank(n) == BannerRank::Call || isShellAlarm(n)
        || (n.urgency == Urgency::Critical && n.category.has_value() && n.category->starts_with("os.battery"));
    if (stays && !n.resident) {
      return 0;
    }
    return n.urgency == Urgency::Critical ? 2 * kDefaultNotificationTimeout : kDefaultNotificationTimeout;
  }
  // Width left for text: 440 - 2 x 8 padding - 40 icon - 150 bar - 40 button - 3 x 12 gaps.
  constexpr float kTitleMaxWidth = 158.0F;
  // The compositor clip uses the same preset (syncDsk), so the fill and the clip stay together.
  // `alone`: a card that opens from nothing or closes to nothing, not out of the island or back into it.
  desk::motion::SpringConfig revealSpring(bool grow, bool alone = false) {
    return Style::spring(
        alone ? (grow ? Tokens::springOpen : Tokens::springClose) : (grow ? Tokens::springMorph : Tokens::springCollapse)
    );
  }
  DskSurfaceClient::Curve clipCurve(bool grow, bool alone) {
    return alone ? (grow ? DskSurfaceClient::Curve::SpringOpen : DskSurfaceClient::Curve::SpringClose)
                 : (grow ? DskSurfaceClient::Curve::SpringIslandExpand : DskSurfaceClient::Curve::SpringIslandCollapse);
  }
  // The spring the compositor really runs for the clip: protocol version < 3 maps the island curves to older ones.
  desk::motion::SpringConfig clipSpring(const DskSurfaceClient& dsk, bool grow, bool alone) {
    const Tokens::Spring* token = &Tokens::springMove;
    switch (dsk.effectiveCurve(clipCurve(grow, alone))) {
    case DskSurfaceClient::Curve::SpringSnappy: token = &Tokens::springSnap; break;
    case DskSurfaceClient::Curve::SpringBouncy:
    case DskSurfaceClient::Curve::SpringOpen: token = &Tokens::springOpen; break;
    case DskSurfaceClient::Curve::SpringClose: token = &Tokens::springClose; break;
    case DskSurfaceClient::Curve::SpringIslandExpand: token = &Tokens::springMorph; break;
    case DskSurfaceClient::Curve::SpringIslandCollapse: token = &Tokens::springCollapse; break;
    default: break;
    }
    return Style::spring(*token);
  }
  // Shadow level (dsk_surface_v1 elevation property): 1 is the float plane (elevation.e2), 2 the over plane (e3). The
  // rest pill floats like the bar islands.
  constexpr double kRestElevation = 1.0;
  constexpr double kExpandedElevation = 2.0;
  constexpr float kMirrorMaxMs = 4000.0F;
  constexpr float kFaceScale = 0.92F;
  constexpr float kMinCardWidth = 240.0F;
  constexpr float kMinCardHeight = 56.0F;
  // Surface bound: a banner with caption, title, two body lines (88) and its action row (12 + 32).
  constexpr const float& kActionHeight = Tokens::spaceP32;
  constexpr const float& kActionGap = Tokens::spaceP8;
  constexpr const float& kActionTop = Tokens::spaceP12;
  // The strips of the waiting banners where the compositor draws no glass shapes: the material alone carries them.
  constexpr std::array<float, 2> kPeekOpacity{0.72F, 0.5F};
  constexpr float kPeekTuck = 0.04F; // of the card's size, each side
  constexpr float kBannerBar = 4.0F;
  float progressRow() { return Tokens::spaceP8 + kBannerBar; }
  float maxCardHeight() { return Tokens::spaceP48 * 2.0F + kActionTop + kActionHeight + progressRow(); }
  constexpr float kCaptionGap = 8.0F;
  float ceil4(float v) { return std::ceil(v / 4.0F) * 4.0F; }
  // The island lays out in tokens px; the surface, clip, blur and input regions are that times the bar's content scale.
  float islandScale(const CenterIslandSpace& space) { return centerIslandScale(space.scale); }
  // A card at the trailing edge has nothing beside it to clear, and room for its shadow at both sides.
  float cardWidth(const CenterIslandSpace& space, std::int32_t outputWidth) {
    return space.end || outputWidth >= kWideOutput ? kWidth : kCompactWidth;
  }
  TOKENS_LIVE(kLiveRadius, Tokens::radiusR28);
  TOKENS_LIVE(kDot, Tokens::componentIslandPrivacyDot);
  TOKENS_LIVE(kRestWidth, Tokens::componentIslandCenterRestWidth);
  constexpr float kArt = 20.0F;
  constexpr float kArtRadius = kArt * 0.5F;
  TOKENS_LIVE(kRestPadding, Tokens::componentIslandEndInset);
  const std::int32_t kShadowPad = ui::surface_shadow::blurRadius() + 2;
  // Layout px between the surface's edge at the bar and the island, for the shadow bleed.
  float edgePad(const CenterIslandSpace& space, std::int32_t lift, float scale) {
    return static_cast<float>(std::min(space.edgeMargin + lift, kShadowPad)) / scale;
  }
  TOKENS_LIVE(kBannerHeight, Tokens::componentIslandCenterBannerHeight);
  TOKENS_LIVE(kBannerRadius, Tokens::componentIslandCenterBannerRadius);
  TOKENS_LIVE(kBannerPad, Tokens::componentIslandCenterBannerPadding);
  TOKENS_LIVE(kExpandedWidth, Tokens::componentIslandCenterExpandedWidth);
  TOKENS_LIVE(kOsdWidth, Tokens::componentIslandCenterOsdWidth);
  TOKENS_LIVE(kOsdHeight, Tokens::componentIslandCenterOsdHeight);
  constexpr float kOsdBarHeight = 4.0F;
  TOKENS_LIVE(kHoverArt, Tokens::componentIslandCenterArt);
  constexpr float kHoverButton = 32.0F;
  constexpr float kHoverGap = 12.0F;
  constexpr float kHoverButtonGap = 8.0F;
  constexpr const float& kCloseInset = Tokens::spaceP8; // banner close button to the card's top and trailing edges
  constexpr auto kScrollEnd = std::chrono::milliseconds(60);
  // wl_pointer axis_source.finger and axis.horizontal_scroll. Not from wayland-client-protocol.h: its math.h puts
  // std::lerp in the global namespace, which clashes with lerp below.
  constexpr std::uint32_t kAxisSourceFinger = 1;
  constexpr std::uint32_t kAxisHorizontal = 1;
  float cardRadius(float height) { return std::min(height * 0.5F, Style::scaledRadius(kBannerRadius)); }
  // Art, three buttons, their gaps and the padding: what the media face needs besides its text.
  float hoverFixed() { return 2.0F * kBannerPad + kHoverArt + 2.0F * kHoverGap + 3.0F * kHoverButton + 2.0F * kHoverButtonGap; }
  constexpr float kIdleTextMax = 220.0F;
  constexpr float kBannerGlyph = 32.0F;
  constexpr float kBarGap = 2.0F;
  constexpr float kBarWidth = 3.0F;
  constexpr auto kCollapseDelay = std::chrono::milliseconds(300);
  constexpr auto kPointDelay = std::chrono::milliseconds(150); // a pointer that only brushes past moves nothing
  constexpr auto kOsdTime = std::chrono::milliseconds(1500);
  constexpr std::string_view kInlineReplyKey = "inline-reply";

  // Play/pause is the inverted "on" button: a label fill under an opaque-surface glyph, in either scheme.
  Button::ButtonPalette onPalette() {
    const ColorSpec label = colorSpecFromRole(ColorRole::SolidRegular);
    const Button::ButtonStateColors normal{.bg = liveLabel(), .border = clearColorSpec(), .label = label};
    return Button::ButtonPalette{
        .normal = normal,
        .hover = {.bg = colorSpecFromRole(ColorRole::Label1, 0.85F), .border = clearColorSpec(), .label = label},
        .pressed = {.bg = liveLabel2(), .border = clearColorSpec(), .label = label},
        .disabled = normal,
    };
  }

  // The first letter of a caller's name in any script; none for a number.
  std::string callerLetter(std::string_view name) {
    const auto lead = name.empty() ? 0U : static_cast<unsigned>(static_cast<unsigned char>(name.front()));
    if (lead < 0x80U) {
      return std::isalpha(static_cast<int>(lead)) != 0 ? std::string(1, static_cast<char>(std::toupper(static_cast<int>(lead))))
                                                       : std::string();
    }
    return std::string(name.substr(0, lead >= 0xF0U ? 4 : lead >= 0xE0U ? 3 : 2));
  }

  std::string timeText() {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_r(&now, &local);
    std::array<char, 16> buffer{};
    const std::size_t n = std::strftime(buffer.data(), buffer.size(), "%H:%M", &local);
    return {buffer.data(), n};
  }

  std::tm localToday() {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_r(&now, &local);
    return local;
  }

  using island_date::localText;
  using island_date::nepaliToday;

  // "Wednesday, 16 December", or "Wednesday, 1 Poush 2083" in B.S.
  std::string fullDateText(bool nepali) {
    const std::tm local = localToday();
    if (const auto bs = nepaliToday(nepali, local)) {
      return std::format("{}, {} {} {}", localText("%A", local), bs->day, bikram_sambat::monthName(bs->month), bs->year);
    }
    return localText("%A, %-d %B", local);
  }

  // "Wed 16 Dec", or "Wed 1 Poush" in B.S.
  std::string dateText(bool nepali) {
    const std::tm local = localToday();
    if (const auto bs = nepaliToday(nepali, local)) {
      return std::format("{} {} {}", localText("%a", local), bs->day, bikram_sambat::monthName(bs->month));
    }
    return localText("%a %-d %b", local);
  }

  float lerp(float a, float b, float t) { return a + (b - a) * t; }

  constexpr float kLaneArt = 22.0F;
  constexpr float kLaneArtRadius = 6.0F;
  constexpr const float& kLaneBarsHeight = Tokens::spaceP16;
  constexpr float kRecordDot = 8.0F;
  float lanePillWidth(const CenterIslandSpace& space, float scale) {
    return island_lane::pillWidth(space.height, scale, kHeight);
  }
  float restPillHeight(const CenterIslandSpace& space, float scale) {
    return std::min(space.height / scale, static_cast<float>(kHeight));
  }

  // Minutes over seconds, stacked like the vertical bar clock.
  std::string stackedElapsedText(std::chrono::steady_clock::time_point since) {
    const auto secs = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - since).count();
    const long long s = std::max<long long>(0, secs);
    return std::format("{:02}\n{:02}", s / 60, s % 60);
  }

  using live_activity::elapsedText;

  // The island's scene root: the island is hovered while the pointer is on the card or on any of its buttons.
  class HoverRoot final : public Node, public HoverTracker {
  public:
    explicit HoverRoot(std::function<void(InputArea*)> onHover) : m_onHover(std::move(onHover)) {}
    void hoverMoved(InputArea* area) override { m_onHover(area); }

  private:
    std::function<void(InputArea*)> m_onHover;
  };

} // namespace

LiveActivityIsland::LiveActivityIsland() : m_transition(transitionHooks()) {}

LiveActivityIsland::~LiveActivityIsland() {
  if (m_notifications != nullptr && m_notificationToken >= 0) {
    m_notifications->removeEventCallback(m_notificationToken);
  }
  m_alive.reset();
  destroySurfaces();
}

void LiveActivityIsland::initialize(WaylandConnection& wayland, ConfigService* config, RenderContext* renderContext) {
  m_wayland = &wayland;
  m_config = config;
  m_renderContext = renderContext;
  m_keyboardFocusConn = wayland.keyboardFocusChanged().connect(
      [this](wl_surface* surface, bool entered) { onKeyboardFocus(surface, entered); }
  );
}

void LiveActivityIsland::setVisibilityCallback(VisibilityCallback callback) {
  m_visibilityCallback = std::move(callback);
}

void LiveActivityIsland::setSpaceProvider(SpaceProvider provider) { m_spaceProvider = std::move(provider); }

void LiveActivityIsland::setBannerCorner(SpaceProvider space, TakenProvider taken) {
  m_bannerSpace = std::move(space);
  m_cornerTaken = std::move(taken);
}

void LiveActivityIsland::setRestSources(
    std::function<PipeWireService*()> pipewire, std::function<MprisService*()> mpris, NotificationManager* notifications,
    OpenCallback open
) {
  m_pipewire = std::move(pipewire);
  m_mpris = std::move(mpris);
  m_notifications = notifications;
  m_open = std::move(open);
  if (m_notifications != nullptr && m_notificationToken < 0) {
    // The island is the only notification surface; with no island the notification stays in the history.
    m_notificationToken = m_notifications->addEventCallback([this](const Notification& n, NotificationEvent event) {
      if (event == NotificationEvent::Listed) {
        return;
      }
      if (event == NotificationEvent::Added && m_notifications->doNotDisturb()
          && n.dndPolicy == NotificationDndPolicy::Respect) {
        return;
      }
      // The open notification center lists the new card itself; a banner would cover its column (proto openNC).
      if (event == NotificationEvent::Added && PanelManager::instance().isOpenPanel("notification-center")) {
        return;
      }
      (void)showBanner(n, event);
    });
  }
}

void LiveActivityIsland::hideDndSuppressed() {
  apply(m_queue.dropIf([](const BannerItem& b) { return b.respectsDnd; }));
}

void LiveActivityIsland::clearBanners() {
  apply(m_queue.dropIf([](const BannerItem&) { return true; }));
}

void LiveActivityIsland::setActivity(std::optional<LiveActivity> activity) {
  const bool hadActivity = m_activity.has_value();
  m_activity = std::move(activity);
  if (!hadActivity && !m_activity.has_value()) {
    apply(m_queue.setActivity(bannerCovered()));
    syncActivityHold();
    return;
  }
  for (auto& inst : m_instances) {
    applyLayer(*inst);
  }
  syncElapsedTimer();
  if (m_activity.has_value()) {
    m_shown = *m_activity;
  }
  Queue::Step step = m_queue.setActivity(bannerCovered());
  step.changed = true;
  apply(step);
  syncActivityHold();
  Announcer::instance().status(m_activity.has_value() ? std::string_view(m_activity->title) : std::string_view());
}

void LiveActivityIsland::placeLevels(Instance& inst, const std::array<float, 6>& levels) {
  if (inst.meter == nullptr) {
    return;
  }
  for (std::size_t i = 0; i < inst.meterBar.size(); ++i) {
    const float h = kMeterBar + std::clamp(levels[i], 0.0F, 1.0F) * (kMeterHeight - kMeterBar);
    // Paint-only: a layout pass would rebuild the whole island content ten times a second.
    inst.meterBar[i]->setFrameSize(kMeterBar, h);
    inst.meterBar[i]->setPosition(static_cast<float>(i) * 2.0F * kMeterBar, std::round((kMeterHeight - h) * 0.5F));
  }
}

void LiveActivityIsland::setLevels(const std::array<float, 6>& levels) {
  if (!m_activity.has_value() || !m_activity->levels.has_value()) {
    return;
  }
  m_activity->levels = levels;
  m_shown.levels = levels;
  for (auto& inst : m_instances) {
    if (inst->surface != nullptr && inst->morph.shown() == Face::Live) {
      placeLevels(*inst, levels);
      inst->surface->requestRedraw();
    }
  }
}

void LiveActivityIsland::openSpeedMenu(Instance& inst) {
  if (!m_activity.has_value() || !m_activity->transport.has_value() || inst.morph.shown() != Face::Live) {
    return;
  }
  const LiveActivity::Transport& transport = *m_activity->transport;
  std::vector<ContextMenuControlEntry> entries;
  entries.reserve(transport.speeds.size());
  for (std::size_t i = 0; i < transport.speeds.size(); ++i) {
    entries.push_back({.id = static_cast<std::int32_t>(i), .label = transport.speeds[i], .radio = true,
                       .toggleState = i == transport.chosen ? 1 : 0});
  }
  if (m_quietMenu == nullptr) {
    m_quietMenu = std::make_unique<ContextMenuPopup>(*m_wayland, *m_renderContext);
  }
  m_quietMenu->setShadowConfig(shadowSettings(m_config->config()));
  m_quietMenu->setOnActivate([this, pick = transport.pick](const ContextMenuControlEntry& entry) {
    if (entry.id >= 0 && pick) {
      pick(static_cast<std::size_t>(entry.id));
    }
  });
  float x = 0.0F;
  float y = 0.0F;
  Node::absolutePosition(inst.speed, x, y);
  m_quietMenu->open(ContextMenuPopupRequest{
      .entries = std::move(entries),
      .minMenuWidth = Tokens::componentMenuFixedWidth * inst.scale * 0.5F,
      .contentScale = inst.scale,
      .anchor = ContextMenuPopup::pointerAnchor(static_cast<std::int32_t>(x), static_cast<std::int32_t>(y)),
      .parent = PopupParent{.surface = inst.surface.get(), .output = m_wayland->outputId(inst.output)},
      .pointerParentSurface = inst.surface.get(),
      .placement = ContextMenuPopup::pointerPlacement(),
  });
}

void LiveActivityIsland::setExtraSources(
    HttpClient* http, std::function<PipeWireSpectrum*()> spectrum, CalendarService* calendar
) {
  m_http = http;
  m_spectrum = std::move(spectrum);
  m_calendar = calendar;
}

std::string LiveActivityIsland::clockText() const {
  // Concept C clock island: "Wed 18 Nov 20:04" (the mockup's double space renders as one), the time in the user's
  // 12/24 h format.
  return dateText(nepaliCalendar()) + " " + clockTime();
}

bool LiveActivityIsland::nepaliCalendar() const {
  return m_config != nullptr && controlCenterSettings(m_config->config()).calendarTab.nepaliCalendar;
}

std::string LiveActivityIsland::clockTime() const {
  return m_config != nullptr ? formatLocalTime(localeSettings(m_config->config()).timeFormat.c_str()) : timeText();
}

void LiveActivityIsland::onTimeTick() {
  if (const std::string minute = timeText(); m_date != clockText() || m_minute != minute) {
    m_minute = minute;
    if (m_banner.has_value() || std::ranges::any_of(m_instances, [](const auto& inst) { return !inst->corner; })) {
      refresh();
    }
  }
}

bool LiveActivityIsland::osdVisible() const { return m_osd.has_value(); }

bool LiveActivityIsland::showOsd(const OsdContent& content) {
  // An OSD briefly takes the island over a live activity; the activity face returns when the OSD ends.
  if (m_instances.empty() || (everyIslandFullscreen() && content.kind != OsdKind::Accessibility)) {
    return false;
  }
  apply(m_queue.showOsd(content));
  return true;
}

bool LiveActivityIsland::showBanner(const Notification& n, NotificationEvent event) {
  const auto item = [this, &n] {
    // A one-time code in the text puts a Copy action first; the shell takes it, the app never sees it.
    const std::optional<VerificationCode> code =
        m_clipboard != nullptr ? notificationVerificationCode(n) : std::nullopt;
    // A web link in the text puts an Open action last. It names the site it goes to, so it shares the row with one other.
    const std::optional<NotificationLink> link = notificationLink(n);
    auto actions = namedActions(n, (link.has_value() ? 2U : 3U) - (code.has_value() ? 1U : 0U) - (link.has_value() ? 1U : 0U));
    if (code.has_value()) {
      actions.insert(actions.begin(), {std::string(kCopyCodeAction), i18n::tr("notifications.copy-code.button", "code", code->code)});
    }
    if (link.has_value()) {
      actions.emplace_back(std::string(kOpenLinkAction), i18n::tr("notifications.open-link", "site", link->site));
    }
    return BannerItem{
        .id = n.id,
        .title = n.summary.empty() || n.hideContent ? notificationDisplayAppName(n) : n.summary,
        .body = n.hideContent ? std::string{} : n.body,
        .tap = opensOnTap(n) ? Tap::Invoke : n.origin == NotificationOrigin::Internal ? Tap::End : Tap::App,
        .appName = notificationDisplayAppName(n),
        .sentName = n.appName,
        .app = {.app = AppMutes::identity(n.desktopEntry.value_or(""), n.appName), .name = notificationDisplayAppName(n),
                .untilEpochSec = {}},
        .progress = n.hideContent ? std::nullopt : n.progress,
        .time = i18n::tr("control-center.detail.notifications.now"),
        .icon = n.icon.value_or(std::string{}),
        .desktopEntry = n.desktopEntry.value_or(std::string{}),
        .imageData = n.hideContent ? NotificationImage{} : n.imageData,
        .actions = std::move(actions),
        .timeoutMs = bannerTimeout(n),
        .rank = bannerRank(n),
        .danger = n.urgency == Urgency::Critical,
        .respectsDnd = n.dndPolicy == NotificationDndPolicy::Respect,
        .thread = notificationKind(n) == NotificationKind::Message
            ? AppMutes::identity(n.desktopEntry.value_or(""), n.appName) + "\n" + n.summary
            : std::string{},
    };
  };
  if (event == NotificationEvent::Closed) {
    // The app or the center closed it: the banner leaves alone, and the one it covered shows again.
    m_consumed.erase(n.id);
    apply(m_queue.dropIf([&n](const BannerItem& b) { return b.id == n.id; }));
    return false;
  }
  // The island has the call as an activity, with its buttons.
  if (!m_instances.empty() && appCall(n).has_value()) {
    m_consumed.insert(n.id);
    apply(m_queue.dropIf([&n](const BannerItem& b) { return b.id == n.id; }));
    return true;
  }
  if (event == NotificationEvent::Updated) {
    if (Queue::Step step; m_queue.update(item(), step)) {
      apply(step);
      return true;
    }
    // The banner already ended: the update must not raise a toast for a notification the island showed.
    return m_consumed.contains(n.id);
  }
  // A banner waits behind a call, recording or transfer (setActivity); only an island-less desktop refuses it.
  if (m_instances.empty()) {
    return false;
  }
  m_consumed.insert(n.id);
  // No island can show it: it stays in the notification center only, and leaving fullscreen does not replay it.
  if (everyIslandFullscreen() && bannerRank(n) == BannerRank::Normal) {
    return true;
  }
  if (m_notifications != nullptr) {
    m_notifications->claimPopup(n.id);
  }
  apply(m_queue.push(item()));
  return true;
}

void LiveActivityIsland::startOsdTimer() {
  const auto time = m_osd.has_value() && m_osd->undo
      ? std::chrono::milliseconds{Tokens::componentToastUndoTimeoutMs}
      : kOsdTime;
  m_osdTimer.start(time, [this, alive = std::weak_ptr<bool>(m_alive)] {
    if (!alive.expired()) {
      apply(m_queue.endOsd());
    }
  });
}

// An OSD with Undo waits while the pointer is over it, so a pointer that needs time can still press it.
void LiveActivityIsland::syncOsdPause() {
  if (!m_osd.has_value() || !m_osd->undo) {
    return;
  }
  if (std::ranges::any_of(m_instances, [](const auto& i) { return i->pointerOver && i->morph.shown() == Face::Osd; })) {
    m_osdTimer.stop();
  } else if (!m_osdTimer.active()) {
    startOsdTimer();
  }
}

void LiveActivityIsland::apply(Queue::Step step) {
  if (step.osd == Queue::TimerCmd::Start) {
    startOsdTimer();
  } else if (step.osd == Queue::TimerCmd::Stop) {
    m_osdTimer.stop();
  }
  if (step.banner == Queue::TimerCmd::Start) {
    // A pointer or a held reply keeps the banner: the timer resumes when it is released.
    if (!m_bannerPausedFor.has_value() || !m_banner.has_value() || m_bannerPausedFor->id != m_banner->id) {
      startBannerTimer(std::chrono::milliseconds{m_banner->timeoutMs});
    }
  } else if (step.banner == Queue::TimerCmd::Stop) {
    if (m_bannerTimer.active() && m_banner.has_value() && m_queue.held() == m_banner->id
        && (!m_bannerPausedFor.has_value() || m_bannerPausedFor->id != m_banner->id)) {
      const auto left = std::chrono::ceil<std::chrono::milliseconds>(m_bannerDeadline - std::chrono::steady_clock::now());
      m_bannerPausedFor = BannerPause{.id = m_banner->id, .left = left};
    }
    m_bannerTimer.stop();
  }
  syncReply();
  syncBannerPause();
  if (std::exchange(m_waiting, m_queue.waiting()) != m_queue.waiting() && !step.changed) {
    for (auto& inst : m_instances) {
      placeBannerPeeks(*inst);
      inst->surface->requestRedraw();
    }
  }
  if (step.changed) {
    updateAllFaces();
    for (auto& inst : m_instances) {
      syncBannerClose(*inst);
      inst->surface->requestLayout();
    }
    if (m_queue.bannerShows()) {
      Announcer::instance().banner(m_banner->id, m_banner->title, m_banner->body, m_banner->rank != BannerRank::Normal);
    }
    rowsChanged();
  }
  if (step.osd == Queue::TimerCmd::Start) {
    syncOsdPause();
  }
  // Last: a close re-enters showBanner, which finds these ids gone.
  if (m_notifications != nullptr) {
    for (const std::uint32_t id : step.released) {
      m_notifications->releasePopup(id);
    }
    if (step.ended.has_value()) {
      m_notifications->popupEnded(*step.ended);
    }
  }
  // Enter and leave only fire when the pointer moves: a banner that starts under a resting pointer pauses here.
  if (step.banner == Queue::TimerCmd::Start) {
    for (auto& inst : m_instances) {
      syncBannerHover(*inst);
    }
  }
  // Under an open card a critical banner shows and a normal one waits, so who is in front decides.
  if (const bool covered = bannerCovered(); covered != m_queue.bannerHidden()) {
    apply(m_queue.setActivity(covered));
  }
}

void LiveActivityIsland::startBannerTimer(std::chrono::milliseconds delay) {
  m_bannerDeadline = std::chrono::steady_clock::now() + delay;
  m_bannerTimer.start(delay, [this, alive = std::weak_ptr<bool>(m_alive)] {
    if (!alive.expired()) {
      endBanner();
    }
  });
}

void LiveActivityIsland::endBanner() { apply(m_queue.endBanner()); }

std::uint32_t LiveActivityIsland::takeBanner() {
  Queue::Step step = m_queue.endBanner();
  const std::uint32_t id = step.ended.value_or(0);
  step.ended.reset();
  apply(step);
  return id;
}

void LiveActivityIsland::refresh() {
  if (m_refreshScheduled) {
    return;
  }
  m_refreshScheduled = true;
  DeferredCall::callLater([this, alive = std::weak_ptr<bool>(m_alive)] {
    if (alive.expired()) {
      return;
    }
    m_refreshScheduled = false;
    refreshNow();
  });
}

std::function<void()> LiveActivityIsland::refresher() {
  return [this, alive = std::weak_ptr<bool>(m_alive)] {
    if (!alive.expired()) {
      refresh();
    }
  };
}

void LiveActivityIsland::refreshNow() {
  ensureSurfaces();
  const std::vector<island_privacy::Row> privacy = privacyRowsNow();
  for (auto& inst : m_instances) {
    inst->privacyRows = privacy;
    inst->privacyOpen = inst->privacyOpen && !privacy.empty();
  }
  if (m_instances.empty() && m_osd.has_value()) {
    apply(m_queue.endOsd());
  }
  if (m_instances.empty() && (m_banner.has_value() || !m_queue.queued().empty())) {
    // With no island at all the banners stay in the notification history.
    apply(m_queue.dropIf([](const BannerItem&) { return true; }));
  }
  apply(m_queue.setApart(!m_instances.empty() && std::ranges::none_of(m_instances, [](const auto& inst) {
    return !inst->corner && showsBanners(*inst);
  })));
  apply(m_queue.setActivity(bannerCovered()));
  updateAllFaces();
  syncBars();
  for (auto& inst : m_instances) {
    inst->surface->requestLayout();
  }
}

void LiveActivityIsland::onOutputChange() { refreshNow(); }

std::vector<island_privacy::Row> LiveActivityIsland::privacyRowsNow() {
  PipeWireService* pipewire = m_pipewire ? m_pipewire() : nullptr;
  if (pipewire == nullptr || m_config == nullptr) {
    return {};
  }
  std::vector<island_privacy::Capture> captures;
  for (const PrivacyCapture& capture : pipewire->privacyState().captures) {
    island_privacy::Kind kind = island_privacy::Microphone;
    switch (capture.kind) {
    case PrivacyCaptureKind::Microphone: break;
    case PrivacyCaptureKind::Camera: kind = island_privacy::Camera; break;
    case PrivacyCaptureKind::Screen: kind = island_privacy::Screen; break;
    }
    captures.push_back({.kind = kind, .appName = capture.appName, .processId = capture.processId});
  }
  const std::vector<island_privacy::Viewer> viewers =
      m_privacyActions.remoteViewers ? m_privacyActions.remoteViewers() : std::vector<island_privacy::Viewer>{};
  const bool recording = m_privacyActions.recording && m_privacyActions.recording();
  return island_privacy::rows(captures, viewers, static_cast<std::uint32_t>(::getpid()), recording);
}

void LiveActivityIsland::ensureSurfaces() {
  if (m_wayland == nullptr || m_renderContext == nullptr || !m_spaceProvider) {
    return;
  }
  const auto dropInstance = [this](const auto& inst) {
    const auto space = spaceOf(inst->output, inst->corner);
    const bool outputGone = std::ranges::none_of(m_wayland->outputs(), [&inst](const auto& output) {
      return output.output == inst->output;
    });
    if (outputGone || !space.has_value() || space->bottom != inst->space.bottom || space->end != inst->space.end
        || space->lane != inst->space.lane || inst->cornerScale != Style::cornerRadiusScale()
        || (space->height > 0.0F
            && (std::abs(islandScale(*space) - inst->scale) > 0.001F || (inLane(*inst) && space->height != inst->space.height)))) {
      inst->animations.cancelAll();
      return true;
    }
    // The live card width depends on the logical output width, which a scale change moves across kWideOutput.
    const auto output = std::ranges::find_if(m_wayland->outputs(), [&inst](const auto& o) { return o.output == inst->output; });
    const float width = cardWidth(*space, output->logicalWidth);
    const bool moved = space->clockOffset != inst->space.clockOffset
        || (space->clockOffset != 0 && static_cast<float>(output->logicalWidth) != inst->outputWidth);
    inst->outputWidth = static_cast<float>(output->logicalWidth);
    const bool resized = width != inst->width;
    if (width != inst->width) {
      kLog.info("center island surface width {} -> {} (logical output width {})", inst->width, width, output->logicalWidth);
      inst->width = width;
      inst->surface->setAnchorAndSize(
          islandAnchor(*space), static_cast<std::uint32_t>(std::ceil(surfaceWidth(*inst) * inst->scale)),
          static_cast<std::uint32_t>(std::ceil(surfaceHeight(*inst) * inst->scale))
      );
      inst->dskTarget.reset();
    }
    if (space->edgeMargin != inst->space.edgeMargin || space->endMargin != inst->space.endMargin) {
      const auto m = surfaceMargins(*inst, *space);
      inst->surface->setMargins(m[0], m[1], m[2], m[3]);
      inst->pad = edgePad(*space, inst->cornerLift, inst->scale);
      if (inLane(*inst)) {
        inst->surface->setAnchorAndSize(
            islandAnchor(*space), static_cast<std::uint32_t>(std::ceil(surfaceWidth(*inst) * inst->scale)),
            static_cast<std::uint32_t>(std::ceil(surfaceHeight(*inst) * inst->scale))
        );
      }
      inst->dskTarget.reset();
    }
    if (moved || (resized && space->clockOffset != 0)) {
      const auto m = surfaceMargins(*inst, *space);
      inst->surface->setAnchorAndSize(
          islandAnchor(*space), static_cast<std::uint32_t>(std::ceil(surfaceWidth(*inst) * inst->scale)),
          static_cast<std::uint32_t>(std::ceil(surfaceHeight(*inst) * inst->scale))
      );
      inst->surface->setMargins(m[0], m[1], m[2], m[3]);
      inst->dskTarget.reset();
    }
    if (space->restless != inst->space.restless) {
      inst->dskTarget.reset();
    }
    if (space->height > 0.0F) {
      inst->space = *space;
    }
    return false;
  };
  std::vector<std::unique_ptr<Instance>> dropped;
  for (auto it = m_instances.begin(); it != m_instances.end();) {
    if (dropInstance(*it)) {
      dropped.push_back(std::move(*it));
      m_quietMenu.reset(); // it may hang from this surface
      it = m_instances.erase(it);
    } else {
      ++it;
    }
  }
  m_transition.retiringOutputsGone([this](std::uint32_t name) {
    return std::ranges::any_of(m_wayland->outputs(), [name](const auto& output) { return output.name == name; });
  });
  syncReply();
  for (auto& inst : dropped) {
    const bool outputPresent = std::ranges::any_of(m_wayland->outputs(), [&inst](const auto& output) {
      return output.output == inst->output;
    });
    const bool animate = outputPresent && m_transitionPredicate && m_transitionPredicate(inst->output);
    retireInstance(std::move(inst), animate);
  }

  // The island first, then the surface of the banners.
  const auto& outputs = m_wayland->outputs();
  for (const auto& [output, corner] : std::views::cartesian_product(outputs, std::array{false, true})) {
    if (!output.done || output.output == nullptr || !output.hasUsableGeometry()) {
      continue;
    }
    if (std::ranges::any_of(m_instances, [&, corner](const auto& inst) {
          return inst->output == output.output && inst->corner == corner;
        })) {
      continue;
    }
    const auto space = spaceOf(output.output, corner);
    if (!space.has_value() || space->height <= 0.0F) {
      continue;
    }

    auto inst = std::make_unique<Instance>();
    inst->output = output.output;
    inst->corner = inst->cornerRest = corner;
    inst->bannersApart = !corner && spaceOf(output.output, true).has_value();
    inst->outputName = output.name;
    inst->space = *space;
    inst->outputWidth = static_cast<float>(output.logicalWidth);
    inst->scale = islandScale(*space);
    inst->cornerScale = Style::cornerRadiusScale();
    inst->width = cardWidth(*space, output.logicalWidth);
    kLog.info("center island surface width {} (logical output width {})", inst->width, output.logicalWidth);
    inst->pad = edgePad(*space, 0, inst->scale);
    const auto surfaceW = static_cast<std::uint32_t>(std::ceil(surfaceWidth(*inst) * inst->scale));
    const auto surfaceH = static_cast<std::uint32_t>(std::ceil(surfaceHeight(*inst) * inst->scale));
    const auto margins = surfaceMargins(*inst, *space);
    inst->surface = std::make_unique<LayerSurface>(
        *m_wayland,
        LayerSurfaceConfig{
            .nameSpace = corner ? "andromeda-notification" : "andromeda-live-activity",
            .layer = LayerShellLayer::Overlay,
            .anchor = islandAnchor(*space),
            .width = surfaceW,
            .height = surfaceH,
            // -1: placed from the screen edge, over the bar's exclusive zone.
            .exclusiveZone = -1,
            .marginTop = margins[0],
            .marginRight = margins[1],
            .marginBottom = margins[2],
            .marginLeft = margins[3],
            .keyboard = LayerShellKeyboard::None,
            .defaultWidth = surfaceW,
            .defaultHeight = surfaceH,
            .prewarmBlur = true,
        }
    );
    inst->surface->setRenderContext(m_renderContext);
    auto* instPtr = inst.get();
    inst->surface->setConfigureCallback([instPtr](std::uint32_t, std::uint32_t) { instPtr->surface->requestLayout(); });
    inst->surface->setPrepareFrameCallback([this, instPtr](bool needsUpdate, bool needsLayout) {
      prepareFrame(*instPtr, needsUpdate, needsLayout);
    });
    inst->surface->setAnimationManager(&inst->animations);
    inst->surface->setFrameTickCallback([this, instPtr](float deltaMs) {
      stepBannerSpring(*instPtr, deltaMs);
      stepBars(*instPtr, deltaMs);
    });
    // A tick asked for while hidden is dropped: a settling card or moving bars ask again when shown.
    inst->surface->setPresenceChangedCallback([this, instPtr](SurfacePresence presence) {
      if (presence == SurfacePresence::Shown
          && (instPtr->dragSpring || (m_barsPlaying && barsDrawn(*instPtr, realSpectrum())))) {
        instPtr->surface->requestFrameTick();
      }
    });
    if (!inst->surface->initialize(output.output)) {
      kLog.warn("failed to create the center island surface on {}", output.connectorName);
      continue;
    }
    inst->surface->setInputRegion({});
    if (inst->dsk = inst->surface->dsk(); inst->dsk != nullptr) {
      if (inst->dsk->hasShapes()) {
        // Glass shapes stack in creation order, first lowest: the media bars' flat shapes, created later, draw over
        // the pill.
        if (inLane(*inst)) {
          inst->pillShape = std::make_unique<DskShapeClient>(*inst->dsk);
        }
        for (auto& peek : inst->peekGlass | std::views::reverse) {
          peek.shape = std::make_unique<DskShapeClient>(*inst->dsk);
          if (inst->dsk->hasSoloProperty()) {
            peek.shape->set(DskSurfaceClient::Property::Solo, {1.0, 0.0, 0.0, 0.0});
          }
          if (roleGlass(*inst)) {
            // One group with the card: the compositor chooses one ink for the whole stack.
            peek.shape->set(DskSurfaceClient::Property::Group, {static_cast<double>(kBarInkGroup), 0.0, 0.0, 0.0});
            peek.shape->set(DskSurfaceClient::Property::Role, DskSurfaceClient::roleValue(glass::Role::Notice));
          }
        }
        inst->cardShape = std::make_unique<DskShapeClient>(*inst->dsk);
      }
      if (roleGlass(*inst)) {
        for (DskShapeClient* shape : {inst->pillShape.get(), inst->cardShape.get()}) {
          if (shape == nullptr) {
            continue;
          }
          shape->set(DskSurfaceClient::Property::Group, {static_cast<double>(kBarInkGroup), 0.0, 0.0, 0.0});
          shape->set(DskSurfaceClient::Property::Role, DskSurfaceClient::roleValue(glass::Role::Bar));
          shape->setOnInk([this, raw = inst.get(), card = shape == inst->cardShape.get()](glass::Ink ink, bool animate) {
            (card && raw->cardRole == glass::Role::Notice ? raw->noticeInk : raw->barInk).take(ink);
            showInks(*raw, animate);
            raw->surface->requestRedraw();
          });
        }
      }
    }
    inst->liveWidth = std::min(inst->width, static_cast<float>(kExpandedWidth));
    inst->restWidth = inLane(*inst) ? lanePillWidth(*space, inst->scale)
                                    : std::min(space->width / inst->scale, static_cast<float>(kRestWidth));
    inst->restLength = inst->restWidth;
    inst->restLead = kRestPadding;
    inst->from = inst->to = inst->cur = faceRect(*inst, Face::Rest);
    syncDsk(*inst, false, false);
    inst->paletteConn = paletteChanged().connect([this, instPtr = inst.get()] {
      // The scene is built on the first configure; a theme change can arrive before it.
      if (instPtr->material == nullptr) {
        return;
      }
      applyContent(*instPtr);
      instPtr->surface->requestRedraw();
    });
    inst->glassConn = Style::glassChanged().connect([this, instPtr = inst.get()] {
      if (instPtr->material != nullptr) {
        applyContent(*instPtr);
        applyReveal(*instPtr, instPtr->reveal);
        instPtr->surface->requestRedraw();
      }
    });
    inst->transitionId = m_transition.add(output.name);
    m_instances.push_back(std::move(inst));
    beginArrival(*m_instances.back());
    updateFace(*m_instances.back());
  }
  for (auto& inst : m_instances) {
    inst->bannersApart = !inst->corner && std::ranges::any_of(m_instances, [&inst](const auto& other) {
      return other->corner && other->output == inst->output;
    });
  }
  syncElapsedTimer();
  syncVisibility();
}

std::optional<CenterIslandSpace> LiveActivityIsland::spaceOf(wl_output* output, bool corner) const {
  const SpaceProvider& provider = corner ? m_bannerSpace : m_spaceProvider;
  return provider ? provider(output) : std::nullopt;
}

void LiveActivityIsland::destroySurfaces() {
  for (auto& inst : m_instances) {
    inst->animations.cancelAll();
    inst->arrivalTimer.stop();
    m_transition.forget(inst->transitionId);
  }
  m_transition.flushRetiring();
  m_quietMenu.reset();
  m_instances.clear();
  syncReply();
  syncBars();
  syncElapsedTimer();
}

shell::ChromeTransition::Hooks LiveActivityIsland::transitionHooks() {
  return {
      .motionEnabled = [] { return MotionService::instance().enabled(); },
      .animateOut =
          [this](shell::ChromeTransition::Id id, shell::ChromeTransition::Finish finish) {
            return animateRetiringOut(id, std::move(finish));
          },
      .destroy = [this](shell::ChromeTransition::Id id) { m_retiring.destroy(id); },
  };
}

void LiveActivityIsland::retireInstance(std::unique_ptr<Instance> instance, bool animate) {
  const shell::ChromeTransition::Id id = instance->transitionId;
  instance->animations.cancelAll();
  instance->arrivalTimer.stop();
  instance->paletteConn.disconnect();
  instance->glassConn.disconnect();
  if (instance->surface != nullptr) {
    instance->surface->setConfigureCallback({});
    instance->surface->setPrepareFrameCallback({});
    instance->surface->setFrameTickCallback({});
    instance->surface->setPresenceChangedCallback({});
    instance->surface->setInputRegion({});
    instance->shellKeyboard = LayerShellKeyboard::None;
    syncKeyboard(*instance);
  }
  rowsChanged();
  if (!animate) {
    m_transition.forget(id);
    return;
  }
  if (instance->surface != nullptr) {
    instance->surface->requestRedraw();
  }
  m_retiring.add(std::move(instance));
  m_transition.retire(id);
}

bool LiveActivityIsland::animateRetiringOut(shell::ChromeTransition::Id id, shell::ChromeTransition::Finish finish) {
  Instance* leaving = m_retiring.find(id);
  // A surface that never got its first configure shows nothing to fade.
  if (leaving == nullptr || leaving->surface == nullptr || leaving->sceneRoot == nullptr || leaving->dsk == nullptr) {
    return false;
  }
  Instance& inst = *leaving;
  const auto& motion = MotionService::instance();
  const shell::ChromeRetirePlan plan = shell::chromeRetirePlan(motion.enabled(), motion.reduced());
  if (!plan.animate) {
    return false;
  }
  shell::chromeAnimateDecorationExit(
      *inst.dsk, plan.translate,
      [this, finish = std::move(finish)](shell::ChromeTransition::EndReason reason) {
        DeferredCall::callLaterIfAlive(m_alive, [finish, reason] { finish(reason); });
      }
  );
  inst.surface->requestRedraw();
  return true;
}

void LiveActivityIsland::beginArrival(Instance& instance) {
  const shell::ChromeTransition::Id id = instance.transitionId;
  if (m_transition.state(id) != shell::ChromeTransition::State::Arriving) {
    return;
  }
  const auto& motion = MotionService::instance();
  const shell::ChromeArrivalPlan plan =
      shell::chromeArrivalPlan(shell::ChromeRole::Bar, motion.enabled(), motion.reduced(), motion.speed());
  // An island that rests hidden or faded has no resting opacity to arrive at.
  const bool restsVisible = !instance.space.restless && instance.space.opacity > 0.99F;
  if (!plan.animate || instance.dsk == nullptr || !restsVisible || !m_transitionPredicate
      || !m_transitionPredicate(instance.output)) {
    m_transition.arrived(id);
    return;
  }
  instance.arriving = true;
  shell::chromeSetDecorationStart(*instance.dsk, plan.translate);
  const auto start = [this, id, scale = plan.translate] {
    Instance* inst = shell::chromeFind(m_instances, id);
    // A surface that lost its dsk object lost the start pose with it: the island is at rest.
    if (inst == nullptr || inst->dsk == nullptr) {
      if (inst != nullptr) {
        inst->arriving = false;
        inst->dskOpacity = 1.0F;
        if (inst->surface != nullptr) {
          inst->surface->requestLayout();
        }
      }
      m_transition.arrived(id);
      return;
    }
    shell::chromeAnimateDecorationArrival(*inst->dsk, scale, [this, id] {
      DeferredCall::callLaterIfAlive(m_alive, [this, id] {
        if (Instance* done = shell::chromeFind(m_instances, id); done != nullptr) {
          done->arriving = false;
          done->dskOpacity = 1.0F;
          // Layout, not redraw: the bar may have hidden the island during the arrival, and only layout sends its opacity.
          done->surface->requestLayout();
        }
        m_transition.arrived(id);
      });
    });
    inst->surface->requestRedraw();
  };
  if (plan.delayMs <= 0.0F) {
    start();
  } else {
    instance.arrivalTimer.start(std::chrono::milliseconds(std::lround(plan.delayMs)), start);
  }
}


bool LiveActivityIsland::inLane(const Instance& inst) { return inst.space.lane != IslandLane::Row; }

bool LiveActivityIsland::sharesRow(const CenterIslandSpace& space) {
  return space.lane == IslandLane::Row && space.livePlaces && !space.restless;
}

bool LiveActivityIsland::barPlays(const CenterIslandSpace& space) { return space.livePlaces && space.restless; }

// The pills beside the clock follow its drawn width while the row has room for it; past that they step back.
void LiveActivityIsland::tellBar(Instance& inst) {
  if (inst.corner) {
    return;
  }
  const bool row = !inLane(inst) && !inst.space.restless;
  const float room = row ? std::max(inst.restWidth, inst.space.glideRoom / inst.scale) : 0.0F;
  const bool covered = inst.morph.shown() != Face::Rest && inst.to.w > room + 0.5F;
  if (std::exchange(inst.covered, covered) != covered && m_cover) {
    m_cover(inst.output, covered);
  }
  if (!row || !m_clockWidth) {
    return;
  }
  const MotionService& motion = MotionService::instance();
  const bool changes = inst.restChangeId != 0 && inst.morph.shown() == Face::Rest && inst.morph.settled()
      && motion.enabled() && !motion.reduced();
  // The bar is another surface: it draws what it hears now a frame after the pill, so it hears the next frame's width.
  const bool follows = inst.dsk != nullptr && !inst.morph.settled();
  const float pxPerSec = changes ? inst.restSpan * inst.animations.velocity(inst.restChangeId)
      : follows                  ? static_cast<float>(inst.morph.shape()[2].velocity())
                                 : 0.0F;
  constexpr float kFrameSec = 1.0F / 60.0F;
  // Without movement the pill takes its new width at once, and so do its neighbours.
  const bool jumps = !motion.enabled() || motion.reduced();
  const float drawn = jumps ? (inst.morph.shown() == Face::Rest ? inst.restWidth : inst.to.w)
                            : (changes ? inst.restWidth - inst.restSpan * (1.0F - inst.restChange) : inst.cur.w) + pxPerSec * kFrameSec;
  m_clockWidth(inst.output, inst.restWidth * inst.scale, 2.0F * std::round(std::min(drawn, room) * 0.5F) * inst.scale);
}

// In the lane the card hangs from the top of the centred pill: twice the tallest card always holds it.
float LiveActivityIsland::surfaceHeight(const Instance& inst) {
  if (inLane(inst)) {
    return 2.0F * maxCardHeight();
  }
  return maxCardHeight() + static_cast<float>(kShadowPad) / inst.scale;
}

// In the lane: the shadow pad, the pill, the gap and the widest card.
float LiveActivityIsland::surfaceWidth(const Instance& inst) {
  return inLane(inst) ? island_lane::surfaceWidth(inst.pad, lanePillWidth(inst.space, inst.scale), inst.width) : inst.width;
}

float LiveActivityIsland::barsHeight(const Instance& inst) { return inLane(inst) ? kLaneBarsHeight : kArt; }

bool LiveActivityIsland::restHidden(const Instance& inst) {
  return inst.morph.shown() == Face::Rest && inst.morph.settled() && (inst.space.restless || inst.space.opacity <= 0.01F);
}

// The layer margin leaves room for the shadow bleed inside the surface, so the island keeps its screen position.
std::int32_t LiveActivityIsland::surfaceMargin(const Instance& inst, const CenterIslandSpace& space) {
  const std::int32_t edge = space.edgeMargin + inst.cornerLift;
  return edge - std::min(edge, kShadowPad);
}

namespace {
  // From a card in the corner to the trailing screen edge, or to what stands there.
  std::int32_t endGap(const CenterIslandSpace& space, std::int32_t shift) {
    return static_cast<std::int32_t>(Tokens::spaceChromeGap) + space.endMargin + shift;
  }
} // namespace

std::array<std::int32_t, 4> LiveActivityIsland::surfaceMargins(const Instance& inst, const CenterIslandSpace& space) {
  switch (space.lane) {
  case IslandLane::Left: return {0, 0, 0, surfaceMargin(inst, space)};
  case IslandLane::Right: return {0, surfaceMargin(inst, space), 0, 0};
  case IslandLane::Row: break;
  }
  const float left = space.clockOffset == 0
      ? 0.0F
      : std::floor((inst.outputWidth - std::ceil(surfaceWidth(inst) * inst.scale)) * 0.5F) + static_cast<float>(space.clockOffset);
  return {space.bottom ? 0 : surfaceMargin(inst, space), space.end ? endMargin(inst, space) : 0, space.bottom ? surfaceMargin(inst, space) : 0,
          static_cast<std::int32_t>(left)};
}

std::uint32_t LiveActivityIsland::islandAnchor(const CenterIslandSpace& space) {
  // One horizontal edge only: the compositor centres the lane surface on the output's height.
  if (space.lane != IslandLane::Row) {
    return space.lane == IslandLane::Left ? LayerShellAnchor::Left : LayerShellAnchor::Right;
  }
  const std::uint32_t edge = space.bottom ? LayerShellAnchor::Bottom : LayerShellAnchor::Top;
  // The compositor centres a row anchored to its edge alone, so a clock off the middle is placed from the left.
  return space.end ? edge | LayerShellAnchor::Right : space.clockOffset != 0 ? edge | LayerShellAnchor::Left : edge;
}

std::int32_t LiveActivityIsland::endMargin(const Instance& inst, const CenterIslandSpace& space) {
  const std::int32_t gap = endGap(space, inst.cornerShift);
  return gap - std::min(gap, kShadowPad);
}

float LiveActivityIsland::endPad(const Instance& inst) {
  return static_cast<float>(std::min(endGap(inst.space, inst.cornerShift), kShadowPad)) / inst.scale;
}

float LiveActivityIsland::cornerCardHeight(const Instance& inst) {
  return (maxCardHeight() + Tokens::componentNotificationStackOffset * static_cast<float>(inst.bannerPeeks.size())) * inst.scale;
}

bool LiveActivityIsland::atRest(const Instance& inst) {
  return inst.morph.shown() == Face::Rest && inst.morph.settled() && !inst.dragSpring;
}

void LiveActivityIsland::placeInCorner(Instance& inst) {
  if (!inst.space.end || !atRest(inst) || !m_cornerTaken || m_wayland == nullptr) {
    return;
  }
  const auto output = std::ranges::find_if(m_wayland->outputs(), [&inst](const auto& o) { return o.output == inst.output; });
  if (output == m_wayland->outputs().end()) {
    return;
  }
  const banner_corner::Place at{
      .edge = static_cast<float>(inst.space.edgeMargin),
      .end = static_cast<float>(endGap(inst.space, 0)),
      .bottom = inst.space.bottom,
  };
  std::vector<banner_corner::Taken> taken = m_cornerTaken(inst.output);
  const auto clearOf = [&](const std::vector<banner_corner::Taken>& these) {
    return banner_corner::clearOf(
        at, {.w = kExpandedWidth * inst.scale, .h = cornerCardHeight(inst)},
        {.w = static_cast<float>(output->logicalWidth), .h = static_cast<float>(output->logicalHeight)},
        Tokens::spaceChromeGap, these
    );
  };
  const banner_corner::Place clear = clearOf(taken);
  std::erase_if(taken, [](const banner_corner::Taken& t) { return t.passing; });
  inst.cornerSecond = clear != clearOf(taken);
  const auto lift = static_cast<std::int32_t>(std::ceil(clear.edge - at.edge));
  const auto shift = static_cast<std::int32_t>(std::ceil(clear.end - at.end));
  if (lift == inst.cornerLift && shift == inst.cornerShift) {
    return;
  }
  inst.cornerLift = lift;
  inst.cornerShift = shift;
  inst.pad = edgePad(inst.space, lift, inst.scale);
  const auto m = surfaceMargins(inst, inst.space);
  inst.surface->setMargins(m[0], m[1], m[2], m[3]);
  snapToRest(inst);
}

void LiveActivityIsland::snapToRest(Instance& inst) {
  inst.animations.cancel(inst.morph.apply(Morph::Snap{Face::Rest}).cancel);
  inst.reveal = 1.0F;
  inst.from = inst.to = inst.cur = faceRect(inst, Face::Rest);
  inst.dskTarget.reset();
  syncDsk(inst, false, false);
  applyReveal(inst, 1.0F);
}

float LiveActivityIsland::cornerReach(const wl_output* output) const {
  for (const auto& inst : m_instances) {
    if (inst->output == output && inst->space.end && inst->space.bottom && !atRest(*inst) && !inst->cornerSecond) {
      return static_cast<float>(inst->space.edgeMargin + inst->cornerLift) + cornerCardHeight(*inst);
    }
  }
  return 0.0F;
}

LiveActivityIsland::Rect LiveActivityIsland::cardRect(const Instance& inst, Face face) const {
  if (face == inst.morph.shown()) {
    return faceRect(inst, face);
  }
  if (face == inst.morph.from()) {
    return inst.morph.fromRect();
  }
  const auto i = static_cast<std::size_t>(face);
  return inst.presence[i] > 0.0F ? inst.leftRect[i] : faceRect(inst, face);
}

LiveActivityIsland::Rect LiveActivityIsland::faceRect(const Instance& inst, Face face) const {
  float w = inst.liveWidth;
  float h = kHeight;
  float radius = Style::scaledRadius(kLiveRadius);
  switch (face) {
  case Face::Rest:
    if (inst.cornerRest) {
      // Its corner at the bar and the screen's end stays where it is.
      const Rect card = faceRect(inst, Face::Banner);
      const Rect rest{.w = card.w * kFaceScale, .h = card.h * kFaceScale};
      return {.x = card.x + card.w - rest.w, .y = inst.space.bottom ? card.y + card.h - rest.h : card.y,
              .w = rest.w, .h = rest.h, .radius = card.radius * kFaceScale};
    }
    if (inLane(inst)) {
      w = lanePillWidth(inst.space, inst.scale);
      h = std::max(w, inst.restLength);
      radius = Style::pillRadius(w, w);
      break;
    }
    h = restPillHeight(inst.space, inst.scale);
    w = inst.restWidth;
    radius = Style::pillRadius(h, h);
    break;
  case Face::HoverIdle:
    w = std::max(inst.restWidth, std::min(inst.faceWidth[static_cast<std::size_t>(face)], inst.liveWidth));
    break;
  case Face::Osd:
    // Concept C: every OSD is a 40 high capsule (a level OSD 240 wide, a text OSD hugs its text).
    w = std::clamp(inst.faceWidth[static_cast<std::size_t>(face)], inst.restWidth, inst.liveWidth);
    h = inst.faceHeight[static_cast<std::size_t>(face)];
    radius = Style::pillRadius(h, h);
    break;
  case Face::HoverMedia:
  case Face::Banner:
  case Face::Live:
  case Face::Privacy:
    // The card sizes to its content: 240..360 wide, 56 or more high on the 4 grid; a 56 card is a capsule.
    w = std::clamp(inst.faceWidth[static_cast<std::size_t>(face)], kMinCardWidth, inst.liveWidth);
    h = std::max(kMinCardHeight, inst.faceHeight[static_cast<std::size_t>(face)]);
    radius = h <= kMinCardHeight ? Style::pillRadius(h, h) : cardRadius(h);
    break;
  }
  if (inLane(inst)) {
    const bool right = inst.space.lane == IslandLane::Right;
    const float sw = surfaceWidth(inst);
    const float sh = surfaceHeight(inst);
    const float pillW = lanePillWidth(inst.space, inst.scale);
    const island_lane::Box pill =
        island_lane::pill(sw, sh, inst.pad, pillW, std::max(pillW, inst.restLength), right);
    const island_lane::Box b = face == Face::Rest ? pill : island_lane::card(pill, sh, w, h, right);
    return Rect{.x = b.x, .y = b.y, .w = b.w, .h = b.h, .radius = radius};
  }
  return Rect{
      .x = inst.space.end ? inst.width - endPad(inst) - w : std::round((inst.width - w) * 0.5F),
      .y = inst.space.bottom ? surfaceHeight(inst) - inst.pad - h : inst.pad,
      .w = w,
      .h = h,
      .radius = radius,
  };
}

void LiveActivityIsland::setFullscreenOutputs(std::vector<wl_output*> outputs) {
  if (m_fullscreenOutputs == outputs) {
    return;
  }
  m_fullscreenOutputs = std::move(outputs);
  // No island can show them now, and hidden they would hold back a call or an alarm: they stay in the center only.
  if (everyIslandFullscreen()) {
    apply(m_queue.dropIf([](const BannerItem& b) { return b.rank == BannerRank::Normal; }));
  }
  updateAllFaces();
  for (auto& inst : m_instances) {
    applyLayer(*inst);
    // The waveform loop stops under a fullscreen window, so the compositor can scan the window out directly.
    inst->surface->requestRedraw();
  }
}

bool LiveActivityIsland::fullscreenOn(const Instance& inst) const {
  return std::ranges::find(m_fullscreenOutputs, inst.output) != m_fullscreenOutputs.end();
}

bool LiveActivityIsland::everyIslandFullscreen() const {
  return !m_instances.empty() && std::ranges::all_of(m_instances, [this](const auto& inst) { return fullscreenOn(*inst); });
}

// The rest pill goes under a fullscreen window (Top layer), so fullscreen video gets direct scanout; an answered call
// at rest goes too. A collapse to rest moves down only when its morph ends.
bool LiveActivityIsland::restUnderFullscreen(const Instance& inst) const {
  return inst.morph.shown() == Face::Rest && inst.morph.settled() && fullscreenOn(inst);
}

void LiveActivityIsland::setUnderEditor(bool underEditor) {
  if (m_underEditor == underEditor) {
    return;
  }
  m_underEditor = underEditor;
  for (auto& inst : m_instances) {
    applyLayer(*inst);
  }
}

void LiveActivityIsland::applyLayer(Instance& inst) {
  inst.surface->setLayer(
      m_underEditor || restUnderFullscreen(inst) ? LayerShellLayer::Top : LayerShellLayer::Overlay
  );
}

LiveActivityIsland::Face LiveActivityIsland::desiredFace(const Instance& inst) const {
  if (inst.corner) {
    const bool shows = m_banner.has_value() && (fullscreenOn(inst) ? m_banner->rank != BannerRank::Normal :!underOpenCard(inst));
    return shows ? Face::Banner : Face::Rest;
  }
  if (fullscreenOn(inst)) {
    // A key gesture changes how every key works, so it is told over fullscreen too.
    if (m_osd.has_value() && m_osd->kind == OsdKind::Accessibility) {
      return Face::Osd;
    }
    if (m_activity.has_value() && m_activity->overFullscreen) {
      return Face::Live;
    }
    return m_banner.has_value() && m_banner->rank != BannerRank::Normal && showsBanners(inst) ? Face::Banner : Face::Rest;
  }
  if (m_osd.has_value()) {
    return Face::Osd;
  }
  if (hidesBanner(inst)) {
    return Face::Live;
  }
  if (m_banner.has_value() && showsBanners(inst) && !underOpenCard(inst)) {
    return Face::Banner;
  }
  if (inst.privacyOpen) {
    return Face::Privacy;
  }
  if (inst.hovered) {
    return inst.hoverMedia ? Face::HoverMedia : Face::HoverIdle;
  }
  return Face::Rest;
}

bool LiveActivityIsland::hidesBanner(const Instance& inst) const {
  // A music hover over a resting status shows the music, not the activity.
  return activityHidesBanner(
      showsActivity(inst), compactActivity(inst), inst.hovered && !inst.hoverMedia, inst.space.restless
  );
}

bool LiveActivityIsland::showsActivity(const Instance& inst) const {
  // Beside its live pills the clock keeps what has a running time (a call, a recording) and what is a card by itself.
  return m_activity.has_value() && !inst.corner
      && (!inst.space.livePlaces || m_activity->overFullscreen || m_activity->card
          || (!inst.space.restless && m_activity->since.has_value()));
}

bool LiveActivityIsland::bannerCovered() const {
  return !m_instances.empty() && std::ranges::all_of(m_instances, [this](const auto& inst) {
    return !showsBanners(*inst) || hidesBanner(*inst) || underOpenCard(*inst);
  });
}

bool LiveActivityIsland::underOpenCard(const Instance& inst) const {
  // A call, an alarm that rings and a critical message do not wait.
  if (m_wayland == nullptr || (m_banner.has_value() && m_banner->rank != BannerRank::Normal)) {
    return false;
  }
  const PanelManager& panels = PanelManager::instance();
  const auto card = panels.activePanelRect();
  const auto output = std::ranges::find_if(m_wayland->outputs(), [&inst](const auto& o) { return o.output == inst.output; });
  if (!card.has_value() || !panels.isOpen() || panels.attachedPanelOutput() != inst.output
      || output == m_wayland->outputs().end()) {
    return false;
  }
  const std::uint32_t anchor = islandAnchor(inst.space);
  const auto margins = surfaceMargins(inst, inst.space); // top, right, bottom, left
  const auto edge = [anchor, &margins](std::uint32_t side, std::size_t i) {
    return (anchor & side) != 0 ? std::optional<float>(static_cast<float>(margins[i])) : std::nullopt;
  };
  const Rect face = faceRect(inst, Face::Banner);
  return island_lane::overlap(
      island_lane::onOutput(
          {.x = face.x, .y = face.y, .w = face.w, .h = face.h}, inst.scale,
          {.outputW = static_cast<float>(output->logicalWidth),
           .outputH = static_cast<float>(output->logicalHeight),
           .surfaceW = surfaceWidth(inst) * inst.scale,
           .surfaceH = surfaceHeight(inst) * inst.scale,
           .top = edge(LayerShellAnchor::Top, 0),
           .right = edge(LayerShellAnchor::Right, 1),
           .bottom = edge(LayerShellAnchor::Bottom, 2),
           .left = edge(LayerShellAnchor::Left, 3)}
      ),
      {.x = static_cast<float>(card->x), .y = static_cast<float>(card->y), .w = static_cast<float>(card->width),
       .h = static_cast<float>(card->height)}
  );
}

void LiveActivityIsland::syncOpenCard() {
  apply(m_queue.setActivity(bannerCovered()));
  updateAllFaces();
}

void LiveActivityIsland::updateAllFaces() {
  for (auto& inst : m_instances) {
    updateFace(*inst);
  }
}

void LiveActivityIsland::updateFace(Instance& inst) {
  const MprisService* mpris = m_mpris ? m_mpris() : nullptr;
  if (inst.hoverMedia && (mpris == nullptr || !mpris->activePlayer().has_value())) {
    inst.hoverMedia = false;
    inst.hovered = inst.hovered && !restingStatus(inst);
  }
  if (m_banner.has_value() || m_osd.has_value() || m_activity.has_value()) {
    placeInCorner(inst); // first: whether an open card lies on the banner depends on where it goes
  }
  const Face face = desiredFace(inst);
  if (face != Face::Rest && !m_underEditor) {
    inst.surface->setLayer(LayerShellLayer::Overlay);
  }
  if (inst.slide == Instance::Slide::Out) {
    if (face == Face::Rest) {
      return;
    }
    slideBanner(inst, true); // it turns round where it is
  }
  if (face == inst.morph.shown()) {
    return;
  }
  // An interrupted morph keeps its speed: project the old px/s onto the new span.
  float velocity = 0.0F;
  if (!inst.morph.settled() && !mirrored(inst)) {
    const float v = inst.animations.velocity(inst.morph.driver());
    const Rect nt = faceRect(inst, face);
    const float os[4] = {inst.to.x - inst.from.x, inst.to.y - inst.from.y, inst.to.w - inst.from.w, inst.to.h - inst.from.h};
    const float ns[4] = {nt.x - inst.cur.x, nt.y - inst.cur.y, nt.w - inst.cur.w, nt.h - inst.cur.h};
    float dot = 0.0F;
    float norm = 0.0F;
    for (int i = 0; i < 4; ++i) {
      dot += v * os[i] * ns[i];
      norm += ns[i] * ns[i];
    }
    velocity = norm > 1.0F ? dot / norm : 0.0F;
  }
  animateReveal(inst, face, velocity);
  if (m_barsPlaying && barsDrawn(inst, realSpectrum())) {
    inst.surface->requestFrameTick();
  }
  inst.surface->requestLayout();
}

void LiveActivityIsland::hoverEnter(Instance& inst) {
  inst.collapse.stop();
  // A lane without glass shapes clips the pill away under its card: the pointer would leave at once and the hover
  // would open and close in a loop. That pill opens its sheet on click instead.
  if (inst.corner || inst.hovered || (inLane(inst) && !laneGlass(inst)) || (m_hoverGate && !m_hoverGate())) {
    return;
  }
  if (sharesRow(inst.space)) {
    if (!inst.point.active()) {
      inst.point.start(kPointDelay, [this, &inst] { openHover(inst); });
    }
    return;
  }
  openHover(inst);
}

void LiveActivityIsland::openHover(Instance& inst) {
  inst.point.stop();
  if (inst.hovered) {
    return;
  }
  const MprisService* mpris = m_mpris ? m_mpris() : nullptr;
  const auto player = mpris != nullptr ? mpris->activePlayer() : std::nullopt;
  const bool playing =
      player.has_value() && player->playbackStatus == PlaybackStatus::Playing && !barPlays(inst.space);
  const bool compactCall = compactActivity(inst);
  // The date pill has no hover face; an expanded activity is already the card. A resting status keeps its pill and
  // its glyph tappable: hovering shows the music card, if any, with the status glyph in it.
  const bool status = restingStatus(inst);
  if (m_activity.has_value() && !status ? !compactCall : !playing) {
    return;
  }
  // The pointer is on the banner or the privacy card, not on the call: the call's card would take their place, and a
  // smaller one would slip out from under the pointer and loop.
  if (const Face face = desiredFace(inst); compactCall && !status && (face == Face::Banner || face == Face::Privacy)) {
    return;
  }
  inst.hoverMedia = !m_activity.has_value() || status;
  inst.hovered = true;
  updateFace(inst);
  apply(m_queue.setActivity(bannerCovered()));
}

void LiveActivityIsland::endHover(Instance& inst) {
  inst.point.stop();
  inst.collapse.stop();
  const bool hovered = std::exchange(inst.hovered, false);
  if (!std::exchange(inst.privacyOpen, false) && !hovered) {
    return;
  }
  updateFace(inst);
  apply(m_queue.setActivity(bannerCovered()));
}

void LiveActivityIsland::hoverLeave(Instance& inst) {
  inst.point.stop();
  if (!inst.hovered && !inst.privacyOpen) {
    return;
  }
  inst.collapse.start(kCollapseDelay, [this, &inst] {
    inst.hovered = false;
    inst.privacyOpen = false;
    updateFace(inst);
    apply(m_queue.setActivity(bannerCovered()));
  });
}

DskSurfaceClient::Value LiveActivityIsland::islandTint(const Instance& inst, Face face) const {
  if (!inst.compositorTint) {
    return glassTintValue(materialRole(), 0.0F, inst.material);
  }
  const float tint = Style::islandGlass().tint;
  return glassTintValue(materialRole(), tint, face == Face::Rest ? inst.material : inst.tint);
}

namespace {
  std::uint32_t monotonicMs() {
    return static_cast<std::uint32_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()
    );
  }

  // Where `node` is drawn under `root`, translations included, before the root's scale.
  std::pair<float, float> scenePlace(const Node* node, const Node* root) {
    float x = 0.0F;
    float y = 0.0F;
    for (const Node* n = node; n != nullptr && n != root; n = n->parent()) {
      x += n->x() + n->translationX();
      y += n->y() + n->translationY();
    }
    return {x, y};
  }

  // Whether a pointer at scene x in the rest pill is over its visible `parts`: their span, grown to at least a small
  // control since a dot or glyph alone is narrower than a finger, over the pill's whole height (the pill takes input
  // only inside itself).
  bool hitsRestParts(const Node* root, std::initializer_list<const Node*> parts, float sceneX, float sceneY) {
    float pointX = 0.0F;
    float pointY = 0.0F;
    if (!Node::mapFromScene(root, sceneX, sceneY, pointX, pointY)) {
      return false;
    }
    float left = std::numeric_limits<float>::max();
    float right = std::numeric_limits<float>::lowest();
    for (const Node* part : parts) {
      if (!part->visible()) {
        continue;
      }
      const float x = scenePlace(part, root).first;
      left = std::min(left, x);
      right = std::max(right, x + part->width());
    }
    if (left > right) {
      return false;
    }
    const float halfW = std::max((right - left) * 0.5F, Tokens::sizeControlS * 0.5F);
    return std::abs(pointX - (left + right) * 0.5F) <= halfW;
  }
} // namespace

bool LiveActivityIsland::hitsPrivacyDots(const Instance& inst, float sceneX, float sceneY) const {
  return inst.morph.shown() == Face::Rest && !inst.privacyRows.empty()
      && hitsRestParts(
             inst.sceneRoot.get(), {inst.divider, inst.micDot, inst.cameraDot, inst.screenDot}, sceneX, sceneY
      );
}

struct LiveActivityIsland::MorphHost {
  LiveActivityIsland& self;
  Instance& inst;

  static std::uint32_t nowMs() { return monotonicMs(); }
  static double speed() { return MotionService::instance().speed(); }
  AnimationManager::Id startDriver() { return self.startMirrorDriver(inst); }
  void cancel(AnimationManager::Id driver) { inst.animations.cancel(driver); }
  // AnimationManager cannot cancel a driver from inside its own tick.
  void reapSoon() {
    auto* selfPtr = &self;
    auto* instPtr = &inst;
    inst.driverReaper.start(std::chrono::milliseconds(1), [selfPtr, instPtr] {
      MorphHost host{*selfPtr, *instPtr};
      instPtr->morph.reap(host);
    });
  }
  void redraw() { inst.surface->requestRedraw(); }
  void reveal(float t) { self.applyReveal(inst, t); }
  void settle() {
    inst.reveal = 1.0F;
    inst.from = inst.to;
    self.applyReveal(inst, 1.0F);
    self.finishReveal(inst);
  }
};

bool LiveActivityIsland::syncDsk(Instance& inst, bool animate, bool continueMirror) {
  if (inst.dsk == nullptr) {
    return false;
  }
  const Face face = inst.morph.shown();
  const bool expanded = face != Face::Rest;
  const Rect r = faceRect(inst, face);
  if (face == Face::Osd) {
    inst.osdRole = inst.cardRole;
  }
  const glass::Role role = face == Face::Banner ? glass::Role::Notice
      : face == Face::Osd                       ? inst.osdRole
                                                : glass::Role::Bar;
  const bool sameRole = std::exchange(inst.cardRole, role) == role;
  if (role == glass::Role::Notice && !sameRole) {
    // The compositor chooses again for each banner.
    inst.noticeInk = {};
  }
  if (inst.dskTarget.has_value() && inst.dskTarget->x == r.x && inst.dskTarget->y == r.y && inst.dskTarget->w == r.w
      && inst.dskTarget->h == r.h && (sameRole || !roleGlass(inst))) {
    return false;
  }
  if (roleGlass(inst)) {
    showInks(inst);
  }
  const double k = inst.scale;
  const DskSurfaceClient::Value clip{r.x * k, r.y * k, r.w * k, r.h * k};
  const DskSurfaceClient::Value radius{r.radius * k, 0.0, 0.0, 0.0};
  const bool level = inst.dsk->hasElevationProperty();
  const double elevation = expanded ? kExpandedElevation : kRestElevation * (inst.space.restless ? 0.0F : inst.space.opacity);
  const bool jump = !inst.dskTarget.has_value() || !animate || !MotionService::instance().enabled();
  // P7a: a rest change that enlarges the pill runs on morph like an expansion, one that shrinks it on collapse.
  const bool grow = expanded || (inst.dskTarget.has_value() && r.w * r.h > inst.dskTarget->w * inst.dskTarget->h);
  if (laneGlass(inst)) {
    syncLaneCard(inst, face, jump, continueMirror, grow);
  } else if (rowGlass(inst)) {
    syncRowCard(inst, face, jump, continueMirror, grow);
  } else if (jump) {
    inst.dsk->set(DskSurfaceClient::Property::Clip, clip);
    inst.dsk->set(DskSurfaceClient::Property::Radius, radius);
    if (inst.dsk->hasTintProperty()) {
      inst.dsk->set(DskSurfaceClient::Property::Tint, islandTint(inst, face));
    }
  } else {
    const auto curve = clipCurve(grow, alone(inst));
    startMirror(inst, r, grow, continueMirror);
    MorphHost host{*this, inst};
    const std::uint32_t generation = inst.morph.retarget(host, clipSpring(*inst.dsk, grow, alone(inst)));
    inst.dsk->animate(DskSurfaceClient::Property::Clip, curve, clip, {}, mirrorStart(inst, generation, continueMirror));
    inst.dsk->animate(DskSurfaceClient::Property::Radius, curve, radius);
    if (inst.dsk->hasTintProperty()) {
      inst.dsk->animate(DskSurfaceClient::Property::Tint, curve, islandTint(inst, face));
    }
    if (level) {
      inst.dsk->animate(DskSurfaceClient::Property::Elevation, curve, {elevation, 0.0, 0.0, 0.0});
    }
  }
  if (laneGlass(inst) || rowGlass(inst)) {
    // The shapes carry the elevation; syncLanePill sets the pill's.
  } else if (level) {
    if (jump) {
      inst.dsk->set(DskSurfaceClient::Property::Elevation, {elevation, 0.0, 0.0, 0.0});
    }
    inst.dskLevel = elevation;
  } else if (expanded) {
    inst.dsk->setElevation(DskSurfaceClient::Elevation::E3);
  } else if (jump) {
    inst.dsk->setElevation(DskSurfaceClient::Elevation::None);
  }
  inst.dskTarget = r;
  // A jump while a morph runs (surface size or margin change) ends that morph: the shell settles on the new rect.
  if (jump && !inst.morph.settled()) {
    MorphHost host{*this, inst};
    inst.morph.jump(host);
    inst.reveal = 1.0F;
    inst.from = inst.to;
    finishReveal(inst);
    applyReveal(inst, 1.0F);
  }
  inst.surface->requestRedraw();
  return true;
}

bool LiveActivityIsland::roleGlass(const Instance& inst) { return inst.dsk != nullptr && inst.dsk->hasGlassRoles(); }

std::optional<LiveActivityIsland::CardLook> LiveActivityIsland::cardLook(const Instance& inst, Face face) const {
  if (roleGlass(inst)) {
    // Always the same pair, so a turn-round halfway runs back along it.
    const bool notice = face != Face::Rest && inst.cardRole == glass::Role::Notice;
    return CardLook{
        DskSurfaceClient::Property::Role,
        DskSurfaceClient::roleValue(glass::Role::Bar, glass::Role::Notice, notice ? 1.0 : 0.0)
    };
  }
  if (inst.dsk->hasTintProperty()) {
    return CardLook{DskSurfaceClient::Property::Tint, islandTint(inst, face)};
  }
  return std::nullopt;
}

void LiveActivityIsland::showInks(Instance& inst, bool animate) {
  if (inst.material == nullptr) {
    return;
  }
  for (std::size_t i = 0; i < kFaceCount; ++i) {
    const auto face = static_cast<Face>(i);
    const glass::Role role = face == Face::Banner ? glass::Role::Notice
        : face == Face::Osd                       ? inst.osdRole
                                                  : glass::Role::Bar;
    Node& node = *inst.faceNode[i];
    (role == glass::Role::Notice ? inst.noticeInk : inst.barInk).show(node, role, animate && node.visible());
  }
}

bool LiveActivityIsland::laneGlass(const Instance& inst) { return inst.pillShape != nullptr; }

bool LiveActivityIsland::rowGlass(const Instance& inst) { return inst.pillShape == nullptr && inst.cardShape != nullptr; }

bool LiveActivityIsland::restingStatus(const Instance& inst) const {
  return compactActivity(inst) && m_activity->compact == LiveActivity::Compact::Status;
}

bool LiveActivityIsland::compactActivity(const Instance& inst) const {
  return showsActivity(inst)
      && activityRestsCompact(
             m_activity->since.has_value(),
             m_activity->compact == LiveActivity::Compact::Call || m_activity->compact == LiveActivity::Compact::Agent,
             inLane(inst) || sharesRow(inst.space),
             m_activity->compact == LiveActivity::Compact::Status
      );
}

void LiveActivityIsland::syncElapsedTimer() {
  // The elapsed time ticks only where a face shows it: a compact face, or the status of a timed activity.
  const bool timedStatus = m_activity.has_value() && m_activity->since.has_value() && m_activity->subtitle.empty();
  const bool timedCompact = m_activity.has_value() && m_activity->since.has_value()
      && std::ranges::any_of(m_instances, [this](const auto& inst) { return compactActivity(*inst); });
  if (timedStatus || timedCompact) {
    if (!m_callTimer.active()) {
      m_callTimer.startRepeating(std::chrono::seconds(1), [this] { refresh(); });
    }
  } else {
    m_callTimer.stop();
  }
}

std::optional<std::pair<float, float>> LiveActivityIsland::surfaceOrigin(const Instance& inst) const {
  const auto& outputs = m_wayland->outputs();
  const auto output = std::ranges::find_if(outputs, [&inst](const auto& o) { return o.output == inst.output; });
  if (inst.surface == nullptr || output == outputs.end()) {
    return std::nullopt;
  }
  const auto w = static_cast<float>(inst.surface->width());
  const auto h = static_cast<float>(inst.surface->height());
  const auto outW = static_cast<float>(output->effectiveLogicalWidth());
  const auto outH = static_cast<float>(output->effectiveLogicalHeight());
  const auto margin = static_cast<float>(surfaceMargin(inst, inst.space));
  // islandAnchor: the compositor centres a lane surface on the output's height and a Top or Bottom row on its width.
  if (inLane(inst)) {
    return std::pair(inst.space.lane == IslandLane::Right ? outW - margin - w : margin, std::floor((outH - h) * 0.5F));
  }
  const float x = inst.space.end ? outW - static_cast<float>(endMargin(inst, inst.space)) - w
                                 : std::floor((outW - w) * 0.5F) + static_cast<float>(inst.space.clockOffset);
  return std::pair(x, inst.space.bottom ? outH - margin - h : margin);
}

std::optional<LiveActivityIsland::SheetSource> LiveActivityIsland::sheetSource(const Instance& inst, Face face) const {
  const auto origin = surfaceOrigin(inst);
  if (!origin.has_value()) {
    return std::nullopt;
  }
  const auto [x0, y0] = *origin;
  const Rect p = faceRect(inst, face);
  const float k = inst.scale;
  const std::array<float, 4> rect{p.x * k, p.y * k, p.w * k, p.h * k};
  return SheetSource{
      .surface = inst.surface->wlSurface(),
      .rect = rect,
      .anchorX = x0 + rect[0] + rect[2] * 0.5F,
      .anchorY = y0 + rect[1] + rect[3] * 0.5F,
      .outputRect = {x0 + rect[0], y0 + rect[1], rect[2], rect[3]},
  };
}

void LiveActivityIsland::tellPointer(const Instance& inst, shell::BarPointer event, float x, float y) const {
  const auto origin = surfaceOrigin(inst);
  if (!m_pointer || !origin.has_value() || inst.space.restless || inst.space.end) {
    return;
  }
  const bool lane = inLane(inst);
  if (event != shell::BarPointer::Leave && inst.morph.shown() != Face::Rest) {
    event = shell::BarPointer::Press;
  }
  m_pointer({
      .event = event,
      .surface = inst.surface->wlSurface(),
      .output = inst.output,
      .edge = lane ? (inst.space.lane == IslandLane::Right ? DockEdge::Right : DockEdge::Left)
          : inst.space.bottom ? DockEdge::Bottom
                              : DockEdge::Top,
      .along = lane ? origin->second + y : origin->first + x,
  });
}

void LiveActivityIsland::syncLanePill(Instance& inst, bool shown) const {
  if (!laneGlass(inst)) {
    return;
  }
  const Rect p = faceRect(inst, Face::Rest);
  const double k = inst.scale;
  const DskSurfaceClient::Value clip = shown ? DskSurfaceClient::Value{p.x * k, p.y * k, p.w * k, p.h * k} : DskSurfaceClient::Value{};
  if (inst.pillClip == clip) {
    return;
  }
  inst.pillShape->set(DskSurfaceClient::Property::Clip, clip);
  inst.pillShape->set(DskSurfaceClient::Property::Radius, {p.radius * k, 0.0, 0.0, 0.0});
  inst.pillClip = clip;
  inst.surface->requestRedraw();
}

void LiveActivityIsland::syncLaneCard(Instance& inst, Face face, bool jump, bool continueMirror, bool grow) {
  const double k = inst.scale;
  const bool expanded = face != Face::Rest;
  // The surface clip spans the surface, so it cuts neither shape and draws no glass of its own.
  inst.dsk->set(DskSurfaceClient::Property::Clip, {0.0, 0.0, surfaceWidth(inst) * k, surfaceHeight(inst) * k});
  inst.dsk->set(DskSurfaceClient::Property::Radius, {});
  if (inst.dsk->hasElevationProperty()) {
    inst.dsk->set(DskSurfaceClient::Property::Elevation, {});
  } else {
    inst.dsk->setElevation(DskSurfaceClient::Elevation::None);
  }
  const Rect r = faceRect(inst, face);
  const Rect pill = faceRect(inst, Face::Rest);
  const DskSurfaceClient::Value clip{r.x * k, r.y * k, r.w * k, r.h * k};
  const DskSurfaceClient::Value radius{r.radius * k, 0.0, 0.0, 0.0};
  const DskSurfaceClient::Value elevation{expanded ? kExpandedElevation : 0.0, 0.0, 0.0, 0.0};
  const bool level = inst.dsk->hasElevationProperty();
  const std::optional<CardLook> look = cardLook(inst, face);
  DskShapeClient& card = *inst.cardShape;
  inst.cardWanted = expanded;
  if (jump) {
    card.set(DskSurfaceClient::Property::Clip, expanded ? clip : DskSurfaceClient::Value{});
    card.set(DskSurfaceClient::Property::Radius, radius);
    if (look) {
      card.set(look->property, look->value);
    }
    if (level) {
      card.set(DskSurfaceClient::Property::Elevation, elevation);
    }
    inst.cardOpen = expanded;
    return;
  }
  if (expanded && !inst.cardOpen) {
    // The card grows out of the pill.
    card.set(DskSurfaceClient::Property::Clip, {pill.x * k, pill.y * k, pill.w * k, pill.h * k});
    card.set(DskSurfaceClient::Property::Radius, {pill.radius * k, 0.0, 0.0, 0.0});
    if (const auto rest = cardLook(inst, Face::Rest)) {
      card.set(rest->property, rest->value);
    }
    inst.cardOpen = true;
  }
  const auto curve = clipCurve(grow, alone(inst));
  startMirror(inst, r, grow, continueMirror);
  MorphHost host{*this, inst};
  const std::uint32_t generation = inst.morph.retarget(host, clipSpring(*inst.dsk, grow, alone(inst)));
  if (!inst.cardOpen) {
    // Only the content moves: no compositor animation to wait for.
    inst.morph.started(host, generation, monotonicMs(), continueMirror);
    return;
  }
  auto* instPtr = &inst;
  card.animate(
      DskSurfaceClient::Property::Clip, curve, clip,
      [instPtr](DskSurfaceClient::EndReason reason) {
        // Shrunk into the pill: the card stops drawing a second glass there.
        if (reason == DskSurfaceClient::EndReason::Finished && !instPtr->cardWanted && instPtr->cardOpen) {
          instPtr->cardShape->set(DskSurfaceClient::Property::Clip, {});
          instPtr->cardOpen = false;
          instPtr->surface->requestRedraw();
        }
      },
      mirrorStart(inst, generation, continueMirror)
  );
  card.animate(DskSurfaceClient::Property::Radius, curve, radius);
  if (look) {
    card.animate(look->property, curve, look->value);
  }
  if (level) {
    card.animate(DskSurfaceClient::Property::Elevation, curve, elevation);
  }
}

void LiveActivityIsland::syncRowCard(Instance& inst, Face face, bool jump, bool continueMirror, bool grow) {
  const double k = inst.scale;
  const bool expanded = face != Face::Rest;
  // The surface clip spans the surface, so it cuts no shape and draws no glass of its own.
  inst.dsk->set(DskSurfaceClient::Property::Clip, {0.0, 0.0, surfaceWidth(inst) * k, surfaceHeight(inst) * k});
  inst.dsk->set(DskSurfaceClient::Property::Radius, {});
  const Rect r = faceRect(inst, face);
  const DskSurfaceClient::Value clip{r.x * k, r.y * k, r.w * k, r.h * k};
  const DskSurfaceClient::Value radius{r.radius * k, 0.0, 0.0, 0.0};
  const double level =
      expanded ? kExpandedElevation : kRestElevation * (inst.space.restless ? 0.0F : inst.space.opacity);
  const std::optional<CardLook> look = cardLook(inst, face);
  DskShapeClient& card = *inst.cardShape;
  inst.dskLevel = level;
  // A restless bar has no rest pill: at rest the card has no clip, so it draws no glass.
  const bool glass = expanded || !inst.space.restless;
  if (jump) {
    card.set(DskSurfaceClient::Property::Clip, glass ? clip : DskSurfaceClient::Value{});
    card.set(DskSurfaceClient::Property::Radius, radius);
    card.set(DskSurfaceClient::Property::Elevation, {level, 0.0, 0.0, 0.0});
    if (look) {
      card.set(look->property, look->value);
    }
    inst.cardOpen = glass;
    return;
  }
  if (!inst.cardOpen) {
    const Rect pill = faceRect(inst, Face::Rest);
    card.set(DskSurfaceClient::Property::Clip, {pill.x * k, pill.y * k, pill.w * k, pill.h * k});
    card.set(DskSurfaceClient::Property::Radius, {pill.radius * k, 0.0, 0.0, 0.0});
    if (const auto rest = cardLook(inst, Face::Rest)) {
      card.set(rest->property, rest->value);
    }
    inst.cardOpen = true;
  }
  const auto curve = clipCurve(grow, alone(inst));
  startMirror(inst, r, grow, continueMirror);
  MorphHost host{*this, inst};
  const std::uint32_t generation = inst.morph.retarget(host, clipSpring(*inst.dsk, grow, alone(inst)));
  auto* instPtr = &inst;
  card.animate(
      DskSurfaceClient::Property::Clip, curve, clip,
      [instPtr](DskSurfaceClient::EndReason reason) {
        if (reason == DskSurfaceClient::EndReason::Finished && instPtr->morph.shown() == Face::Rest
            && instPtr->space.restless && instPtr->cardOpen) {
          instPtr->cardShape->set(DskSurfaceClient::Property::Clip, {});
          instPtr->cardOpen = false;
          instPtr->surface->requestRedraw();
        }
      },
      mirrorStart(inst, generation, continueMirror)
  );
  card.animate(DskSurfaceClient::Property::Radius, curve, radius);
  card.animate(DskSurfaceClient::Property::Elevation, curve, {level, 0.0, 0.0, 0.0});
  if (look) {
    card.animate(look->property, curve, look->value);
  }
}

// The mirror starts with the compositor's own first frame, so the content keeps to its glass.
std::function<void(std::uint32_t)>
LiveActivityIsland::mirrorStart(Instance& inst, std::uint32_t generation, bool continueMirror) {
  return [this, instPtr = &inst, generation, continueMirror](std::uint32_t timeMs) {
    MorphHost host{*this, *instPtr};
    instPtr->morph.started(host, generation, timeMs, continueMirror);
  };
}

bool LiveActivityIsland::alone(const Instance& inst) {
  return inst.cornerRest && (inst.morph.shown() == Face::Rest || inst.morph.from() == Face::Rest);
}

bool LiveActivityIsland::mirrored(const Instance& inst) { return inst.dsk != nullptr && MotionService::instance().enabled(); }

// Same springs as the compositor's clip and radius (SurfaceMotion::animate): a running one keeps its velocity.
void LiveActivityIsland::startMirror(Instance& inst, const Rect& target, bool grow, bool continueFrom) {
  MorphHost host{*this, inst};
  inst.morph.startShape(
      host, {inst.cur.x, inst.cur.y, inst.cur.w, inst.cur.h, inst.cur.radius},
      {target.x, target.y, target.w, target.h, target.radius}, clipSpring(*inst.dsk, grow, alone(inst)), continueFrom
  );
}

void LiveActivityIsland::stepMirror(Instance& inst) {
  MorphHost host{*this, inst};
  inst.morph.step(host);
}

// The timer drives stepMirror; the mirror springs settle the morph, or the cap ends it at the target.
AnimationManager::Id LiveActivityIsland::startMirrorDriver(Instance& inst) {
  auto* instPtr = &inst;
  auto id = std::make_shared<AnimationManager::Id>(0);
  *id = inst.animations.animateTimer(
      0.0F, 1.0F, kMirrorMaxMs / MotionService::instance().speed(), Easing::Linear, [this, instPtr](float) { stepMirror(*instPtr); },
      [this, instPtr, id] { driverDone(*instPtr, *id); }, &inst
  );
  return *id;
}

void LiveActivityIsland::driverDone(Instance& inst, AnimationManager::Id driver) {
  MorphHost host{*this, inst};
  inst.morph.driverDone(host, driver);
}

void LiveActivityIsland::finishReveal(Instance& inst) {
  applyLayer(inst);
  if (inst.morph.shown() == Face::Rest && inst.dsk != nullptr && !inst.dsk->hasElevationProperty()) {
    inst.dsk->setElevation(DskSurfaceClient::Elevation::None);
  }
  if (inst.morph.shown() != Face::Banner && inst.dragOffset != 0.0F && !inst.dragSpring) {
    applyBannerOffset(inst, 0.0F);
  }
  // A settled Rest hands its media bars to the compositor loop now; prepareFrame runs only on the next content change.
  syncBarShapes(inst);
}

void LiveActivityIsland::prepareFrame(Instance& inst, bool needsUpdate, bool needsLayout) {
  const auto width = static_cast<float>(inst.surface->width());
  const auto height = static_cast<float>(inst.surface->height());
  if (width <= 0.0F || height <= 0.0F) {
    return;
  }
  m_renderContext->makeCurrent(inst.surface->renderTarget());
  UiPhaseScope layoutPhase(UiPhase::Layout);
  const bool build = inst.sceneRoot == nullptr || std::round(inst.sceneRoot->width() * inst.scale) != width
      || std::round(inst.sceneRoot->height() * inst.scale) != height;
  if (build) {
    buildScene(inst, width / inst.scale, height / inst.scale);
    syncBannerClose(inst, false);
  }
  if (build || needsUpdate || needsLayout) {
    applyContent(inst);
    applyReveal(inst, inst.reveal);
  }
  syncBarShapes(inst);
  if (m_barsPlaying && barsLoop(inst, realSpectrum())) {
    inst.surface->requestFrameTick();
  }
}

void LiveActivityIsland::buildScene(Instance& inst, float width, float height) {
  const Style::PlainDefaults plain; // sceneRoot scales it all
  inst.sceneRoot = std::make_unique<HoverRoot>([this, target = &inst](InputArea* area) {
    if (area == nullptr) {
      hoverLeave(*target);
    } else if (area != target->restArea) {
      hoverEnter(*target); // restArea's own enter and motion decide, as they know if the pointer is on the privacy dots
    }
    setBannerHover(*target, area != nullptr);
  });
  inst.bannerIconKey.clear();
  inst.bannerSwap.forget();
  inst.bannerCloseOn = false; // the new close button starts hidden; prepareFrame syncs it
  inst.barShapeKey.reset(); // the new bar boxes show until syncBarShapes hides them
  inst.sceneRoot->setSize(width, height);
  inst.sceneRoot->setTransformOrigin(0.0F, 0.0F);
  inst.sceneRoot->setScale(inst.scale);
  inst.surface->setSceneRoot(inst.sceneRoot.get());
  auto* instPtr = &inst;

  // The farthest edge first: every edge draws under the one in front of it, and all under the card.
  for (std::size_t i = inst.bannerPeeks.size(); i-- > 0;) {
    auto strip = ui::node({});
    strip->setClipChildren(true);
    strip->setVisible(false);
    auto card = ui::box({
        .out = &inst.bannerPeeks[i].card,
        .fill = colorSpecFromRole(materialRole(), kPeekOpacity[i]),
    });
    card->setBorder(colorSpecFromRole(ColorRole::GlassCardEdge), 0.5F);
    strip->addChild(std::move(card));
    inst.bannerPeeks[i].strip = strip.get();
    inst.sceneRoot->addChild(std::move(strip));
  }

  auto shadowBox = ui::box({.out = &inst.shadow});
  shadowBox->setStyle(ui::surface_shadow::style(
      shadowSettings(m_config->config()), Style::islandGlass().tint, ui::surface_shadow::Shape{}
  ));
  auto material = ui::box({.out = &inst.material});
  material->setClipChildren(true);
  auto tint = ui::box({
      .out = &inst.tint,
      .fill = colorSpecFromRole(materialRole(), Style::islandGlass().tint),
  });
  tint->setClipChildren(true);

  const auto dot = [&](Box** out, ColorSpec fill) {
    return ui::box({
        .out = out,
        .fill = std::move(fill),
        .radius = kDot * 0.5F,
        .width = kDot,
        .height = kDot,
        .visible = false,
    });
  };
  const auto artPlaceholder = [](float size, float radius, float glyphSize) {
    return ui::row(
        {.align = FlexAlign::Center,
         .justify = FlexJustify::Center,
         .fill = colorSpecFromRole(ColorRole::Label3, 0.25F),
         .radius = radius,
         .width = size,
         .height = size},
        ui::glyph({.glyph = "music", .glyphSize = glyphSize, .color = colorSpecFromRole(ColorRole::Label2)})
    );
  };

  // In a vertical bar's lane the rest content stacks top to bottom (DESIGN.md "Vertical-bar live island").
  const bool lane = inLane(inst);
  const FlexDirection restDirection = lane ? FlexDirection::Vertical : FlexDirection::Horizontal;
  const float restArtSize = lane ? kLaneArt : kArt;
  const float restArtRadius = lane ? Style::scaledRadius(kLaneArtRadius) : kArtRadius;
  const float barsH = barsHeight(inst);
  auto bars = ui::node({.width = kBarWidth * 3.0F + kBarGap * 2.0F, .height = barsH});
  inst.bars = bars.get();
  for (std::size_t i = 0; i < inst.barBox.size(); ++i) {
    auto bar = ui::box({.out = &inst.barBox[i], .fill = colorSpecFromRole(ColorRole::Accent), .radius = 1.5F});
    bar->setSize(kBarWidth, 6.0F);
    bar->setPosition(static_cast<float>(i) * (kBarWidth + kBarGap), (barsH - 6.0F) * 0.5F);
    bars->addChild(std::move(bar));
  }
  auto restArt = artPlaceholder(restArtSize, restArtRadius, 14.0F);
  inst.artPlaceholder = restArt.get();
  auto mediaGroup = ui::flex(restDirection, {.align = FlexAlign::Center, .gap = Style::spaceSm, .visible = false});
  mediaGroup->addChild(std::move(restArt));
  mediaGroup->addChild(ui::image(
      {.out = &inst.art, .fit = ImageFit::Cover, .radius = restArtRadius, .width = restArtSize, .height = restArtSize, .visible = false}
  ));
  mediaGroup->addChild(ui::label({
      .out = &inst.mediaTitle,
      .fontSize = Tokens::typeFootnote.size,
      .color = colorSpecFromRole(ColorRole::Label1),
      .maxLines = 1,
      .visible = !lane,
  }));
  mediaGroup->addChild(std::move(bars));
  inst.mediaGroup = mediaGroup.get();
  const float restFont = Tokens::typeBody.size;
  const auto restWeight = FontWeight::SemiBold;
  auto restContent = ui::flex(
      restDirection, {.align = FlexAlign::Center, .gap = lane ? Style::spaceSm : Tokens::componentIslandSymbolGap}
  );
  restContent->addChild(std::move(mediaGroup));
  restContent->addChild(ui::glyph({
      .out = &inst.callGlyph,
      .glyph = "phone-call",
      .glyphSize = Tokens::componentBarIcon,
      .color = colorSpecFromRole(ColorRole::Success),
      .visible = false,
  }));
  restContent->addChild(ui::box({
      .out = &inst.recordDot,
      .fill = colorSpecFromRole(ColorRole::Danger),
      .radius = kRecordDot * 0.5F,
      .width = kRecordDot,
      .height = kRecordDot,
      .visible = false,
  }));
  restContent->addChild(ui::label({
      .out = &inst.weekday,
      .fontSize = Tokens::typeCaption.size,
      .fontWeight = static_cast<FontWeight>(Tokens::typeCaption.weight),
      .color = colorSpecFromRole(ColorRole::Label2),
      .maxLines = 1,
      .visible = false,
  }));
  // In the lane the day number, or minutes over seconds of a call: tabular, like the vertical bar clock. In a row the
  // date has a no-break space beside the time, so the two read as one line and each can come or go alone.
  auto clockRow = ui::flex(restDirection, {.align = FlexAlign::Center, .gap = 0.0F});
  inst.clockRow = clockRow.get();
  clockRow->addChild(ui::label({
      .out = &inst.date,
      .fontSize = restFont,
      .fontWeight = restWeight,
      .fontFeatures = lane ? std::optional<std::string>("tnum") : std::nullopt,
      .color = colorSpecFromRole(ColorRole::Label1),
      .maxLines = lane ? 2 : 1,
      .textAlign = lane ? std::optional<TextAlign>(TextAlign::Center) : std::nullopt,
  }));
  clockRow->addChild(ui::box({
      .out = &inst.between,
      .fill = colorSpecFromRole(ColorRole::Label3),
      .width = 1.0F,
      .height = Tokens::componentIslandDividerHeight,
      .visible = false,
  }));
  clockRow->addChild(ui::label({
      .out = &inst.time,
      .fontSize = restFont,
      .fontWeight = restWeight,
      .fontFeatures = "tnum", // the pills beside it do not move with every minute
      .color = colorSpecFromRole(ColorRole::Label1),
      .maxLines = 1,
      .visible = !lane,
  }));
  restContent->addChild(std::move(clockRow));
  restContent->addChild(ui::box({
      .out = &inst.divider,
      .fill = colorSpecFromRole(ColorRole::Label3),
      .width = lane ? Tokens::componentIslandDividerHeight : 1.0F,
      .height = lane ? 1.0F : Tokens::componentIslandDividerHeight,
      .visible = false,
  }));
  restContent->addChild(dot(&inst.micDot, colorSpecFromRole(ColorRole::Accent)));
  restContent->addChild(dot(&inst.cameraDot, colorSpecFromRole(ColorRole::Accent)));
  restContent->addChild(dot(&inst.screenDot, colorSpecFromRole(ColorRole::Danger)));
  inst.mediaTitle->setLineHeight(Tokens::typeFootnote.line);
  inst.weekday->setLineHeight(Tokens::typeCaption.line);
  if (lane) {
    inst.date->setLineHeight(Tokens::typeBody.line);
  } // in a row the clock stands on the line of the pills beside it, which use the font's own box
  inst.animations.cancel(inst.restChangeId);
  inst.restChangeId = 0;
  inst.restChange = 1.0F;
  inst.restLaidOut = false;
  {
    std::size_t i = 0;
    for (Node* part : std::initializer_list<Node*>{
             inst.mediaGroup, inst.callGlyph, inst.recordDot, inst.date, inst.between, inst.time, inst.divider,
             inst.micDot, inst.cameraDot, inst.screenDot
         }) {
      inst.restParts[i++] = RestPart{.node = part, .shown = part->visible()};
    }
  }
  inst.faceNode[static_cast<std::size_t>(Face::Rest)] = restContent.get();
  material->addChild(std::move(restContent));

  // Live card (call, recording, transfer).
  auto title = ui::label({
      .out = &inst.title,
      .fontSize = Tokens::typeHeadline.size,
      .fontWeight = static_cast<FontWeight>(Tokens::typeHeadline.weight),
      .color = liveLabel(),
      .maxWidth = kTitleMaxWidth,
      .maxLines = 1,
  });
  auto subtitle = ui::label({
      .out = &inst.subtitle,
      .fontSize = Tokens::typeFootnote.size,
      .fontFeatures = "tnum",
      .color = liveLabel2(),
      .maxWidth = kTitleMaxWidth,
      .maxLines = 1,
  });

  const auto iconCircle = [](Glyph** out, float size) {
    return ui::row(
        {
            .align = FlexAlign::Center,
            .justify = FlexJustify::Center,
            .fill = colorSpecFromRole(ColorRole::Accent),
            .radius = size * 0.5F,
            .width = size,
            .height = size,
        },
        ui::glyph({
            .out = out,
            .glyphSize = Tokens::componentIslandIcon,
            .color = colorSpecFromRole(ColorRole::OnAccent),
        })
    );
  };

  auto lead = iconCircle(&inst.icon, kIcon);
  inst.iconCircle = lead.get();
  lead->addChild(ui::label({
      .out = &inst.iconLetter,
      .fontSize = Style::fontSizeTitle,
      .fontWeight = FontWeight::SemiBold,
      .color = liveLabel(),
      .maxLines = 1,
  }));
  auto content = ui::row(
      {
          .align = FlexAlign::Center,
          .gap = Tokens::componentIslandGroupGap,
          .paddingH = kPadding,
          .width = inst.width,
          .height = kHeight,
      },
      std::move(lead),
      ui::column(
          {.align = FlexAlign::Stretch, .flexGrow = 1.0F},
          std::move(title),
          std::move(subtitle),
          ui::progressBar({
              .out = &inst.progress,
              .fill = colorSpecFromRole(ColorRole::Accent),
              .track = colorSpecFromRole(ColorRole::Fill2),
              .radius = kProgressHeight * 0.5F,
              .height = kProgressHeight,
          })
      ),
      ui::row({.out = &inst.meter, .align = FlexAlign::Center, .gap = kMeterBar, .height = kMeterHeight}),
      ui::button({
          .out = &inst.textAction,
          .text = std::string(),
          .fontSize = Tokens::typeFootnote.size,
          .paddingH = Tokens::spaceP12,
          .radius = Tokens::spaceP12,
          .height = Tokens::spaceP24,
          .onClick =
              [this] {
                if (m_activity.has_value() && m_activity->textAction.has_value() && m_activity->textAction->run) {
                  m_activity->textAction->run();
                }
              },
      }),
      ui::button({
          .out = &inst.third,
          .glyph = "bell-off",
          .glyphSize = Tokens::componentIslandIcon,
          .radius = kButton * 0.5F,
          .width = kButton,
          .height = kButton,
          .visible = false,
          .onClick =
              [this] {
                if (m_activity.has_value() && m_activity->thirdAction) {
                  m_activity->thirdAction();
                }
              },
      }),
      ui::button({
          .out = &inst.secondary,
          .glyph = "bell-off",
          .glyphSize = Tokens::componentIslandIcon,
          .radius = kButton * 0.5F,
          .width = kButton,
          .height = kButton,
          .onClick =
              [this] {
                if (m_activity.has_value() && m_activity->secondaryAction) {
                  m_activity->secondaryAction();
                }
              },
      }),
      ui::button({
          .out = &inst.action,
          .glyph = "close",
          .glyphSize = Tokens::componentIslandIcon,
          .radius = kButton * 0.5F,
          .width = kButton,
          .height = kButton,
          .onClick =
              [this] {
                if (m_activity.has_value() && m_activity->action) {
                  m_activity->action();
                }
              },
      })
  );
  inst.title->setLineHeight(Tokens::typeHeadline.line);
  inst.subtitle->setLineHeight(Tokens::typeFootnote.line);
  inst.third->setCustomPalette(livePalette());
  inst.secondary->setCustomPalette(livePalette());
  inst.action->setCustomPalette(livePalette());
  for (Box*& bar : inst.meterBar) {
    bar = static_cast<Box*>(inst.meter->addChild(ui::box({
        .fill = colorSpecFromRole(ColorRole::Accent),
        .radius = kMeterBar * 0.5F,
        .width = kMeterBar,
        .height = kMeterBar,
    })));
  }

  const auto transportButton = [this](Button** out, std::string_view glyph, std::function<void()> LiveActivity::Transport::* press) {
    return ui::button({
        .out = out,
        .glyph = std::string(glyph),
        .glyphSize = Tokens::componentIslandIcon,
        .radius = kButton * 0.5F,
        .width = kButton,
        .height = kButton,
        .onClick = [this, press] {
          if (m_activity.has_value() && m_activity->transport.has_value() && (*m_activity->transport).*press) {
            ((*m_activity->transport).*press)();
          }
        },
    });
  };
  auto face = ui::column(
      {.align = FlexAlign::Stretch, .width = inst.width},
      std::move(content),
      ui::row(
          {.out = &inst.transport, .align = FlexAlign::Center, .gap = kPadding, .paddingH = kPadding, .height = kButton},
          ui::button({
              .out = &inst.speed,
              .text = std::string(),
              .fontSize = Tokens::typeFootnote.size,
              .radius = Tokens::spaceP12,
              .height = Tokens::spaceP24,
              .onClick = [this, instPtr = &inst] { openSpeedMenu(*instPtr); },
          }),
          ui::spacer(),
          transportButton(&inst.back, "media-prev", &LiveActivity::Transport::back),
          transportButton(&inst.pause, "media-pause", &LiveActivity::Transport::toggle),
          transportButton(&inst.forward, "media-next", &LiveActivity::Transport::forward),
          ui::spacer(),
          ui::row({.out = &inst.speedBalance})
      )
  );
  inst.back->accessibleState().name = i18n::tr("live-activity.previous-sentence");
  inst.forward->accessibleState().name = i18n::tr("live-activity.next-sentence");
  inst.speed->setCustomPalette(livePalette());
  inst.back->setCustomPalette(ghostPalette());
  inst.pause->setCustomPalette(accentPalette());
  inst.forward->setCustomPalette(ghostPalette());
  inst.faceNode[static_cast<std::size_t>(Face::Live)] = face.get();
  tint->addChild(std::move(face));

  // Media hover face.
  const auto player = [this]() -> std::optional<MprisPlayerInfo> {
    const MprisService* mpris = m_mpris ? m_mpris() : nullptr;
    return mpris != nullptr ? mpris->activePlayer() : std::nullopt;
  };
  const auto control = [this, instPtr, player](bool (MprisService::*fn)(const std::string&)) {
    return [this, instPtr, player, fn] {
      MprisService* mpris = m_mpris ? m_mpris() : nullptr;
      if (const auto p = player(); mpris != nullptr && p.has_value()) {
        (mpris->*fn)(p->busName);
      }
      instPtr->surface->requestLayout();
    };
  };
  const auto mediaButton = [&](Button** out, const char* glyph, bool filled, std::function<void()> onClick) {
    auto button = ui::button({
        .out = out,
        .glyph = glyph,
        .glyphSize = Tokens::sizeSymbol,
        .radius = kHoverButton * 0.5F,
        .width = kHoverButton,
        .height = kHoverButton,
        .onClick = std::move(onClick),
    });
    (*out)->setCustomPalette(filled ? onPalette() : livePalette());
    (*out)->accessibleState().name = liveActionName(glyph);
    return button;
  };
  const float hoverArtRadius = Style::innerRadius(cardRadius(kBannerHeight), kBannerPad);
  auto hoverArtPlaceholder = artPlaceholder(kHoverArt, hoverArtRadius, 20.0F);
  inst.hoverArtPlaceholder = hoverArtPlaceholder.get();
  auto hoverRow = ui::row(
      {.align = FlexAlign::Center, .gap = kHoverGap, .width = inst.width, .height = kHoverArt},
      std::move(hoverArtPlaceholder),
      ui::image({.out = &inst.hoverArt, .fit = ImageFit::Cover, .radius = hoverArtRadius, .width = kHoverArt, .height = kHoverArt, .visible = false}),
      ui::column(
          {.align = FlexAlign::Start, .flexGrow = 1.0F},
          ui::label({
              .out = &inst.hoverTitle,
              .fontSize = Tokens::typeHeadline.size,
              .fontWeight = static_cast<FontWeight>(Tokens::typeHeadline.weight),
              .color = liveLabel(),
              .maxLines = 1,
              .autoScroll = true,
          }),
          ui::label({
              .out = &inst.hoverArtist,
              .fontSize = Tokens::typeFootnote.size,
              .color = liveLabel2(),
              .maxLines = 1,
              .autoScroll = true,
          })
      ),
      ui::row(
          {.align = FlexAlign::Center, .gap = kHoverButtonGap},
          mediaButton(
              &inst.hoverStatus, "player-pause", false,
              [this, instPtr] {
                if (restingStatus(*instPtr) && m_activity->open) {
                  endHover(*instPtr);
                  m_activity->open(instPtr->output);
                }
              }
          ),
          mediaButton(&inst.prev, "media-prev", false, control(&MprisService::previous)),
          mediaButton(&inst.playPause, "media-play", true, control(&MprisService::playPause)),
          mediaButton(&inst.next, "media-next", false, control(&MprisService::next))
      )
  );
  auto hoverMedia = ui::column(
      {.align = FlexAlign::Stretch, .gap = kHoverGap, .paddingV = kBannerPad, .paddingH = kBannerPad, .width = inst.width, .height = kBannerHeight},
      std::move(hoverRow),
      ui::progressBar({
          .out = &inst.hoverProgress,
          .fill = liveLabel(),
          .track = colorSpecFromRole(ColorRole::Fill2),
          .radius = kProgressHeight * 0.5F,
          .height = kProgressHeight,
      })
  );
  inst.hoverTitle->setLineHeight(Tokens::typeHeadline.line);
  inst.hoverArtist->setLineHeight(Tokens::typeFootnote.line);
  inst.faceNode[static_cast<std::size_t>(Face::HoverMedia)] = hoverMedia.get();
  tint->addChild(std::move(hoverMedia));

  // Idle hover face: time, date, next event.
  auto hoverIdle = ui::row(
      {.align = FlexAlign::Center, .gap = 12.0F, .paddingH = 16.0F, .width = inst.width, .height = kHeight},
      ui::label({
          .out = &inst.idleTime,
          .fontSize = Tokens::typeTitle1.size,
          .fontWeight = FontWeight::SemiBold,
          .color = liveLabel(),
          .maxLines = 1,
      }),
      ui::column(
          {.align = FlexAlign::Start, .flexGrow = 1.0F},
          ui::label({
              .out = &inst.idleDate,
              .fontSize = Tokens::typeFootnote.size,
              .fontWeight = FontWeight::SemiBold,
              .color = liveLabel(),
              .maxLines = 1,
          }),
          ui::label({
              .out = &inst.idleEvent,
              .fontSize = Tokens::typeFootnote.size,
              .color = liveLabel2(),
              .maxLines = 1,
          })
      )
  );
  inst.idleDate->setLineHeight(Tokens::typeFootnote.line);
  inst.idleEvent->setLineHeight(Tokens::typeFootnote.line);
  inst.faceNode[static_cast<std::size_t>(Face::HoverIdle)] = hoverIdle.get();
  tint->addChild(std::move(hoverIdle));

  auto privacy = privacyFace(inst);
  inst.faceNode[static_cast<std::size_t>(Face::Privacy)] = privacy.get();
  tint->addChild(std::move(privacy));

  // OSD face.
  auto osd = ui::row(
      {.align = FlexAlign::Center,
       .justify = FlexJustify::Center,
       .gap = Tokens::spaceP12,
       .width = inst.width,
       .height = kOsdHeight},
      ui::glyph({.out = &inst.osdGlyph, .glyphSize = Tokens::componentIslandIcon, .color = liveLabel()}),
      ui::progressBar({
          .out = &inst.osdBar,
          .fill = liveLabel(),
          .track = colorSpecFromRole(ColorRole::SliderTrack),
          .radius = kOsdBarHeight * 0.5F,
          .height = kOsdBarHeight,
          .flexGrow = 1.0F,
      }),
      ui::label({
          .out = &inst.osdValue,
          .fontSize = Tokens::typeBody.size,
          .fontWeight = FontWeight::SemiBold,
          .fontFeatures = "tnum",
          .color = liveLabel(),
          .minWidth = 40.0F, // reserves the width of "100%", so the level bar does not move with the digits
          .maxLines = 1,
          .textAlign = TextAlign::End,
      })
  );
  osd->addChild(makeUndoButton(&inst.osdUndo, 1.0F, [this] {
    if (m_osd.has_value() && m_osd->undo) {
      m_osd->undo();
    }
  }));
  inst.osdUndo->setVisible(false);
  inst.osdUndo->setParticipatesInLayout(false);
  inst.osdValue->setLineHeight(Tokens::typeBody.line);
  inst.faceNode[static_cast<std::size_t>(Face::Osd)] = osd.get();
  tint->addChild(std::move(osd));

  // Banner face: the app icon (image-data, icon, desktop entry) over the accent glyph tile fallback.
  auto bannerIcon = ui::node({.width = kBannerGlyph, .height = kBannerGlyph});
  auto bannerCircle = iconCircle(&inst.bannerGlyph, kBannerGlyph);
  inst.bannerCircle = bannerCircle.get();
  bannerCircle->setRadius(Style::scaledRadius(Tokens::radiusR8)); // the fallback is a tile like the app icon it stands in for
  bannerIcon->addChild(std::move(bannerCircle));
  bannerIcon->addChild(ui::image({
      .out = &inst.bannerImage,
      .fit = ImageFit::Cover,
      .radius = Style::scaledRadius(Tokens::radiusR8),
      .width = kBannerGlyph,
      .height = kBannerGlyph,
      .visible = false,
  }));
  auto bannerText = ui::row(
      {.align = FlexAlign::Center, .gap = Tokens::spaceP12},
      std::move(bannerIcon),
      ui::column(
          {.align = FlexAlign::Stretch, .flexGrow = 1.0F},
          ui::row(
              {.align = FlexAlign::Center, .gap = kCaptionGap},
              ui::label({
                  .out = &inst.bannerApp,
                  .fontSize = Tokens::typeCaption.size,
                  .fontWeight = static_cast<FontWeight>(Tokens::typeCaption.weight),
                  .color = liveLabel2(),
                  .maxLines = 1,
                  .flexGrow = 1.0F,
              }),
              ui::label({
                  .out = &inst.bannerTime,
                  .fontSize = Tokens::typeCaption.size,
                  .fontWeight = static_cast<FontWeight>(Tokens::typeCaption.weight),
                  .color = liveLabel2(),
                  .maxLines = 1,
              })
          ),
          ui::label({
              .out = &inst.bannerTitle,
              .fontSize = Tokens::typeHeadline.size,
              .fontWeight = static_cast<FontWeight>(Tokens::typeHeadline.weight),
              .color = liveLabel(),
              .maxLines = 1,
          }),
          ui::label({
              .out = &inst.bannerBody,
              .fontSize = Tokens::typeFootnote.size,
              .color = liveLabel2(),
              .maxLines = 2,
          })
      )
  );
  // Icon and text, then the action pills across the whole card (12 above).
  auto banner = ui::column(
      {.align = FlexAlign::Stretch,
       .justify = FlexJustify::Center,
       .padding = kBannerPad,
       .width = inst.width,
       .height = kBannerHeight},
      std::move(bannerText),
      ui::row(
          {.out = &inst.bannerProgressRow, .align = FlexAlign::End, .height = progressRow(), .visible = false},
          ui::progressBar({
              .out = &inst.bannerProgress,
              .fill = colorSpecFromRole(ColorRole::Accent),
              .track = colorSpecFromRole(ColorRole::Fill2),
              .radius = kBannerBar * 0.5F,
              .height = kBannerBar,
              .flexGrow = 1.0F,
          })
      ),
      bannerActionRow(inst)
  );
  inst.bannerGlyph->setGlyph("bell");
  inst.bannerApp->setLineHeight(Tokens::typeCaption.line);
  inst.bannerTime->setLineHeight(Tokens::typeCaption.line);
  inst.bannerTitle->setLineHeight(Tokens::typeHeadline.line);
  inst.bannerBody->setLineHeight(Tokens::typeFootnote.line);
  // The close button covers the time in the top trailing corner while the pointer is over the banner.
  banner->addChild(ui::button({
      .out = &inst.bannerClose,
      .glyph = "close",
      .name = i18n::tr("window-menu.close"),
      .glyphSize = Tokens::sizeSymbolInline,
      .controlHeight = Tokens::sizeControlS,
      .radius = Tokens::sizeControlS * 0.5F,
      .width = Tokens::sizeControlS,
      .height = Tokens::sizeControlS,
      .visible = false,
      .participatesInLayout = false,
      .onClick =
          [this, instPtr] {
            if (drawsBanner(*instPtr)) {
              closeBanner();
            }
          },
  }));
  inst.bannerClose->setCustomPalette(livePalette());
  inst.bannerClose->setOpacity(0.0F);
  inst.faceNode[static_cast<std::size_t>(Face::Banner)] = banner.get();
  tint->addChild(std::move(banner));

  auto ring = ui::box({.out = &inst.ring, .fill = clearColorSpec()});
  // The stroke lies over every face; it must not take the hits meant for the face buttons.
  ring->setHitTestVisible(false);
  auto restArea = ui::inputArea({
      .acceptedButtons = InputArea::buttonMask(BTN_LEFT) | InputArea::buttonMask(BTN_RIGHT),
      .onEnter =
          [this, instPtr](const InputArea::PointerData& d) {
            instPtr->onPrivacyDots = hitsPrivacyDots(*instPtr, d.sceneX, d.sceneY);
            if (!instPtr->onPrivacyDots) {
              hoverEnter(*instPtr);
            }
          },
      .onLeave = [instPtr] { instPtr->onPrivacyDots = false; },
      .onMotion =
          [this, instPtr](const InputArea::PointerData& d) {
            if (instPtr->onPrivacyDots && !hitsPrivacyDots(*instPtr, d.sceneX, d.sceneY)) {
              instPtr->onPrivacyDots = false;
              hoverEnter(*instPtr);
            }
            bannerDragMove(*instPtr, d.sceneX, d.sceneY);
          },
      .onPress =
          [this, instPtr](const InputArea::PointerData& d) {
            if (d.button == BTN_LEFT) {
              if (d.pressed) {
                instPtr->pressedBanner = instPtr->bannerSwap.drawn();
              }
              d.pressed ? bannerDragStart(*instPtr, d.sceneX, d.sceneY)
                        : bannerDragEnd(*instPtr, InputClock::now);
            } else if (d.button == BTN_RIGHT && d.pressed) {
              openQuietMenu(*instPtr, d.sceneX, d.sceneY);
            }
          },
      .onClick =
          [this, instPtr](const InputArea::PointerData& d) {
            if (d.button != BTN_LEFT || std::exchange(instPtr->dragMoved, false)) {
              return;
            }
            if (instPtr->morph.shown() == Face::Privacy) {
              endHover(*instPtr);
              return;
            }
            if (hitsPrivacyDots(*instPtr, d.sceneX, d.sceneY)) {
              instPtr->privacyOpen = true;
              updateFace(*instPtr);
              return;
            }
            if (instPtr->morph.shown() == Face::Live) {
              if (m_activity.has_value() && m_activity->open) {
                m_activity->open(instPtr->output);
              }
              return;
            }
            const bool fromBanner = instPtr->morph.shown() == Face::Banner;
            if (fromBanner && m_banner.has_value() && m_banner->card != instPtr->pressedBanner) {
              return; // another banner took the card since the press
            }
            const auto source = sheetSource(*instPtr, Face::Rest);
            if (inLane(*instPtr)) {
              // The sheet opens beside the pill, where a hover card would lie.
              endHover(*instPtr);
            }
            // A popup's tap never opens the notification panel.
            if (fromBanner) {
              if (!m_banner.has_value()) {
                return;
              }
              switch (m_banner->tap) {
              case Tap::Invoke: {
                const std::string token = m_wayland->requestActivationToken(instPtr->surface->wlSurface());
                const std::uint32_t id = takeBanner();
                if (m_notifications != nullptr && !m_notifications->invokeAction(id, "default", token, true)) {
                  m_notifications->popupEnded(id);
                }
                return;
              }
              case Tap::End:
                endBanner();
                return;
              case Tap::App: {
                const BannerItem ended = *m_banner;
                endBanner();
                if (m_openSender) {
                  m_openSender(ended.desktopEntry, ended.sentName);
                }
                return;
              }
              }
              return;
            }
            // A resting status opens its own page from its glyph, an agent also from its time; the rest of the pill keeps
            // the calendar.
            if (instPtr->morph.shown() != Face::HoverMedia && compactActivity(*instPtr)
                && (inLane(*instPtr)
                    || (m_activity->compact == LiveActivity::Compact::Status
                        && hitsRestParts(instPtr->sceneRoot.get(), {instPtr->callGlyph}, d.sceneX, d.sceneY))
                    || (m_activity->compact == LiveActivity::Compact::Agent
                        && hitsRestParts(
                            instPtr->sceneRoot.get(),
                            {instPtr->callGlyph, sharesRow(instPtr->space) ? instPtr->date : instPtr->time}, d.sceneX,
                            d.sceneY
                        )))) {
              if (m_activity->open) {
                m_activity->open(instPtr->output);
              }
              return;
            }
            if (sharesRow(instPtr->space) && instPtr->morph.shown() == Face::Rest && compactActivity(*instPtr)) {
              openHover(*instPtr); // a press does not wait for the pointer to rest
              return;
            }
            const bool mediaFace = instPtr->morph.shown() == Face::HoverMedia;
            if (mediaFace || (inLane(*instPtr) && instPtr->mediaGroup->visible())) {
              const MprisService* mpris = m_mpris ? m_mpris() : nullptr;
              const auto player = mpris != nullptr ? mpris->activePlayer() : std::nullopt;
              if (player.has_value() && m_openPlayer) {
                endHover(*instPtr);
                m_openPlayer(player->busName, player->desktopEntry);
                return;
              }
            }
            // The resting date pill opens the calendar, as the clock does.
            if (m_open) {
              m_open(instPtr->output, "calendar", source);
            }
          },
      .onAxisHandler = [this, instPtr](const InputArea::PointerData& d) { return bannerScroll(*instPtr, d); },
  });
  inst.restArea = restArea.get();

  // The area hosts the island so a hit on any of its nodes reaches it; the face buttons are deeper areas and win.
  // The input region limits the pointer to the visible card.
  restArea->setSize(width, height);
  restArea->addChild(std::move(shadowBox));
  restArea->addChild(std::move(material));
  restArea->addChild(std::move(tint));
  restArea->addChild(std::move(ring));
  inst.sceneRoot->addChild(std::move(restArea));
  inst.inputDispatcher.setSceneRoot(inst.sceneRoot.get());
  inst.inputDispatcher.setCursorShapeCallback([this](std::uint32_t serial, CursorShape shape) {
    m_wayland->setCursorShape(serial, std::to_underlying(shape));
  });
}

void LiveActivityIsland::loadArt(Instance& inst, Renderer& renderer, const std::string& url) {
  // The hover art decodes on first hover only; a failed or finished url is not retried.
  const bool wantHover = inst.morph.shown() == Face::HoverMedia && !url.empty() && inst.hoverArtUrl != url;
  if (url != inst.artUrl) {
    inst.art->clear(renderer);
    inst.hoverArt->clear(renderer);
    inst.artUrl.clear();
    inst.hoverArtUrl.clear();
  } else if (!wantHover) {
    return;
  }
  if (url.empty()) {
    return;
  }
  const std::string path =
      mpris::resolveArtworkSource(m_http, m_pendingArt, url, refresher(), std::weak_ptr<void>(m_alive));
  if (path.empty()) {
    return;
  }
  bool ok = true;
  if (inst.artUrl != url) {
    inst.artUrl = url;
    ok = inst.art->load(renderer, path, {.targetSize = 64, .mipmap = true, .decode = {.centerSquareCrop = true}})
        != ImageLoad::Failed;
  }
  if (inst.morph.shown() == Face::HoverMedia) {
    inst.hoverArtUrl = url;
    ok = inst.hoverArt->load(renderer, path, {.targetSize = 96, .mipmap = true, .decode = {.centerSquareCrop = true}})
            != ImageLoad::Failed
        && ok;
  }
  if (!ok) {
    kLog.warn("center island artwork load failed url=\"{}\" path=\"{}\"", url, path);
  }
}

void LiveActivityIsland::syncAppearance(Instance& inst) {
  if (roleGlass(inst)) {
    inst.compositorTint = true;
    showInks(inst);
    return;
  }
  const bool liquid = inst.dsk != nullptr && inst.dsk->hasLiquidProperty() && !Style::reduceTransparency();
  inst.compositorTint = liquid && inst.dsk->hasTintProperty() && Style::compositorDrawsTint();
  applyIslandTone(*inst.material);
  applyIslandTone(*inst.tint);
  if (inst.dsk == nullptr || !inst.dsk->hasLiquidProperty()) {
    return;
  }
  const auto send = [&](auto& target) {
    sendPlainGlass(target, *inst.dsk, Style::islandGlass(), liquid, inst.compositorTint, inst.material);
  };
  send(*inst.dsk);
  for (DskShapeClient* shape : {inst.pillShape.get(), inst.cardShape.get()}) {
    if (shape != nullptr) {
      send(*shape);
    }
  }
  for (const auto& peek : inst.peekGlass) {
    if (peek.shape != nullptr) {
      send(*peek.shape);
    }
  }
}

bool LiveActivityIsland::drawsBanner(const Instance& inst) const {
  return m_banner.has_value() && inst.bannerSwap.drawn() == m_banner->card;
}

bool LiveActivityIsland::syncBannerSwap(Instance& inst) {
  if (!m_banner.has_value()) {
    return false;
  }
  const bool seen = MotionService::instance().enabled() && inst.presence[static_cast<std::size_t>(Face::Banner)] > 0.0F;
  const auto step = inst.bannerSwap.show(m_banner->card, seen);
  if (step.start) {
    auto* instPtr = &inst;
    inst.animations.cancel(inst.bannerSwapId);
    inst.bannerSwapId = inst.animations.animateSpring(
        0.0F, 1.0F, revealSpring(true),
        [this, instPtr](float t) {
          if (instPtr->bannerSwap.travel(t, m_banner.has_value() ? m_banner->card : 0)) {
            instPtr->surface->requestLayout();
          }
          applyReveal(*instPtr, instPtr->reveal);
        },
        [this, instPtr] {
          instPtr->bannerSwapId = 0;
          instPtr->bannerSwap.done();
          applyReveal(*instPtr, instPtr->reveal);
        },
        &inst
    );
  }
  return step.fill;
}

void LiveActivityIsland::applyContent(Instance& inst) {
  Renderer& renderer = inst.surface->renderTarget().renderer();
  syncAppearance(inst);
  inst.material->setFill(
      colorSpecFromRole(materialRole(), inst.compositorTint ? 0.0F : Style::islandGlass().tint)
  );
  inst.tint->setFill(colorSpecFromRole(
      materialRole(), inst.compositorTint ? 0.0F : Style::islandGlass().tint
  ));
  inst.ring->setBorder(inst.space.border, islandStrokeWidth(inst.space.borderWidth));

  std::uint8_t captured = 0;
  for (const island_privacy::Row& row : inst.privacyRows) {
    captured |= row.kinds;
  }
  const bool mic = (captured & island_privacy::Microphone) != 0;
  const bool camera = (captured & island_privacy::Camera) != 0;
  const bool screen = (captured & island_privacy::Screen) != 0;
  const MprisService* mpris = m_mpris ? m_mpris() : nullptr;
  const auto player = mpris != nullptr ? mpris->activePlayer() : std::nullopt;
  const bool playing =
      player.has_value() && player->playbackStatus == PlaybackStatus::Playing && !barPlays(inst.space) && !inst.corner;
  m_date = clockText();
  const bool compactCall = compactActivity(inst);
  const bool lane = inLane(inst);
  const float barsFrom = inst.bars->translationX();
  std::array<RestPart, kRestParts> before = inst.restParts;
  for (RestPart& part : before) {
    const auto [x, y] = scenePlace(part.node, inst.sceneRoot.get());
    part.fromX = x;
    part.fromY = y;
    part.fromOpacity = part.node->visible() ? part.node->opacity() : 0.0F;
    part.fromScale = part.node->scale();
  }
  const bool resting = compactCall && m_activity->compact == LiveActivity::Compact::Status;
  inst.mediaGroup->setVisible(playing && (!compactCall || resting));
  bool newSong = false;
  if (playing) {
    // A stopped player keeps its title and its width, so the media part leaves as it was drawn.
    const std::string& title = !player->title.empty() ? player->title : player->identity;
    newSong = !lane && inst.mediaGroup->visible() && inst.restParts[0].shown && inst.mediaTitle->text() != title;
    inst.mediaTitle->setText(title);
    inst.mediaTitle->setMaxWidth(kCenterIslandRestMaxWidth);
  }
  // A status rests as its glyph beside the clock or the music; a timed activity puts its elapsed time in the clock's place.
  const bool timed = compactCall && !resting;
  const bool recording = timed && m_activity->compact == LiveActivity::Compact::Recording;
  const bool agent = timed && m_activity->compact == LiveActivity::Compact::Agent;
  // Between its live pills the time of day stays beside a running one: "04:12 | 14:20".
  const bool drop = sharesRow(inst.space);
  const bool sharing = drop && screen && !timed;
  inst.callGlyph->setVisible((compactCall && !recording) || sharing);
  if (sharing) {
    inst.callGlyph->setGlyph("screen-share");
    inst.callGlyph->setColor(colorSpecFromRole(ColorRole::Danger));
  } else if (compactCall && !recording) {
    inst.callGlyph->setGlyph(resting || agent ? m_activity->glyph : "phone-call");
    inst.callGlyph->setColor(
        colorSpecFromRole(resting ? ColorRole::Warning : agent ? ColorRole::Accent : ColorRole::Success)
    );
  }
  inst.recordDot->setVisible(recording);
  const bool clock = !playing;
  inst.date->setVisible(lane ? clock || timed : clock && (!timed || drop));
  inst.time->setVisible(!lane);
  inst.clockRow->setVisible(inst.date->visible() || inst.time->visible());
  // In the lane the elapsed time takes the activity's colour: green for a call, red for a recording, plain for an agent.
  inst.date->setColor(colorSpecFromRole(
      !(lane || drop) || !timed || agent ? ColorRole::Label1
          : recording ? ColorRole::Danger
                      : ColorRole::Success
  ));
  inst.weekday->setVisible(lane && clock && !timed);
  if (lane) {
    const auto date = island_date::laneDate(nepaliCalendar(), localToday());
    inst.weekday->setText(date.weekday);
    inst.date->setText(timed ? stackedElapsedText(*m_activity->since) : date.day);
  } else {
    const bool two = drop && (timed || sharing);
    // A right-to-left row puts the time on the date's left.
    const std::string date = Style::rtl() ? "\u00a0" + dateText(nepaliCalendar()) : dateText(nepaliCalendar()) + " ";
    const std::string elapsed = timed ? elapsedText(*m_activity->since) : std::string();
    inst.date->setText(
        two && agent ? m_activity->placeTitle + " " + elapsed : two && timed ? elapsed : sharing ? i18n::tr("live-activity.sharing") : date
    );
    inst.time->setText(timed && !drop ? elapsed : clockTime());
    inst.between->setVisible(two);
    static_cast<Flex*>(inst.clockRow)->setGap(two ? Tokens::spaceP8 : 0.0F);
    static_cast<Flex*>(inst.faceNode[static_cast<std::size_t>(Face::Rest)])
        ->setGap(two ? Tokens::spaceP8 : Tokens::componentIslandSymbolGap);
  }
  // One red mark for the screen is enough: a recording and a share already show theirs.
  const bool screenMark = screen && !(drop && (recording || sharing));
  inst.divider->setVisible((mic || camera || screenMark) && !inst.between->visible());
  inst.micDot->setVisible(mic);
  inst.cameraDot->setVisible(camera);
  inst.screenDot->setVisible(screenMark);
  // With no player the art stays loaded, so the media part leaves with its art.
  if (player.has_value()) {
    loadArt(inst, renderer, mpris::effectiveArtUrl(*player));
  }
  const bool hasArt = inst.art->hasImage();
  inst.art->setVisible(hasArt);
  inst.artPlaceholder->setVisible(!hasArt);
  inst.hoverArt->setVisible(inst.hoverArt->hasImage());
  inst.hoverArtPlaceholder->setVisible(!inst.hoverArt->hasImage());
  const bool held = inst.space.besidePills;
  const float free = !lane && inst.space.width > 0.0F ? inst.space.width / inst.scale : kCenterIslandRestMaxWidth;
  const float widest = std::min({kCenterIslandRestMaxWidth, free, held ? inst.space.clockRoom / inst.scale : free});
  if (!lane && !inst.mediaGroup->visible()) {
    // Past the room its neighbours leave, the date gives way, or in a long call the time of day.
    Node* rest = inst.faceNode[static_cast<std::size_t>(Face::Rest)];
    rest->layout(renderer);
    if (agent && drop && rest->width() + 2.0F * kRestPadding > widest) {
      // The symbol says it too.
      inst.date->setText(elapsedText(*m_activity->since));
      rest->layout(renderer);
    }
    if (rest->width() + 2.0F * kRestPadding > widest) {
      (drop && timed ? inst.time : inst.date)->setVisible(false);
      inst.between->setVisible(false);
    }
  }
  if (!lane && inst.mediaGroup->visible()) {
    // In a narrow room the title goes first, then the cover, then the waveform: the time always stands whole.
    Node* rest = inst.faceNode[static_cast<std::size_t>(Face::Rest)];
    inst.mediaTitle->setVisible(true);
    inst.bars->setVisible(true);
    const auto over = [&] {
      rest->layout(renderer);
      return rest->width() + 2.0F * kRestPadding - widest;
    };
    if (const float past = over(); past > 0.0F && inst.mediaTitle->width() - past < 24.0F) {
      inst.mediaTitle->setVisible(false);
      if (over() > 0.0F) {
        inst.art->setVisible(false);
        inst.artPlaceholder->setVisible(false);
        inst.mediaGroup->setVisible(over() <= 0.0F);
      }
    }
  }
  const float lastRestWidth = inst.restWidth;
  const float titleOpacity = newSong ? 0.0F : inst.mediaTitle->opacity();
  const bool restChanged = prepareRestChange(inst, before, lane, newSong);
  Node* restNode = inst.faceNode[static_cast<std::size_t>(Face::Rest)];
  restNode->layout(renderer);
  inst.restLaidOut = true;
  if (lane) {
    const bool textFirst = !compactCall && !playing;
    const bool textLast = !(mic || camera || screen) && (compactCall || !playing);
    const island_lane::Length length = island_lane::pillLength(restNode->height(), textFirst, textLast);
    inst.restLength = length.height;
    inst.restPadTop = length.padTop;
    inst.restWidth = lanePillWidth(inst.space, inst.scale);
    inst.restLead = kRestPadding;
  } else {
    // Music hugs its row with the art inset like an end-cap symbol (rulebook R5); the date keeps the 160 minimum.
    const bool media = inst.mediaGroup->visible();
    const bool cover = media && (inst.art->visible() || inst.artPlaceholder->visible());
    inst.restLead = cover ? std::max(0.0F, (restPillHeight(inst.space, inst.scale) - kArt) * 0.5F) : kRestPadding;
    const float pads = inst.restLead + kRestPadding;
    const float restCap = widest;
    if (media && restNode->width() + pads > restCap) {
      // The title takes what the art, the waveform and the privacy dots leave.
      const float over = restNode->width() + pads - restCap;
      inst.mediaTitle->setMaxWidth(std::max(24.0F, inst.mediaTitle->width() - over));
      restNode->layout(renderer);
    }
    const float minWidth = media ? 0.0F : static_cast<float>(kRestWidth);
    // Even, so the clock stands on whole pixels in the middle.
    inst.restWidth = std::min(restCap, 2.0F * std::ceil(std::max(minWidth, restNode->width() + pads) * 0.5F));
  }
  if (restChanged) {
    inst.titleFrom = titleOpacity;
    inst.barsFrom = barsFrom;
    startRestChange(inst, lastRestWidth);
  }
  inst.liveWidth = std::min(inst.width, static_cast<float>(kExpandedWidth));

  // Live card.
  const LiveActivity& a = m_shown;
  if (!a.glyph.empty()) {
    inst.icon->setGlyph(a.glyph);
  }
  inst.title->setText(a.title);
  const bool call = a.key == "call";
  const std::string letter = call && !a.nameless ? callerLetter(a.title) : std::string();
  if (call && !a.nameless && letter.empty()) {
    inst.icon->setGlyph("user");
  }
  inst.icon->setVisible(letter.empty());
  inst.iconLetter->setVisible(!letter.empty());
  inst.iconLetter->setText(letter);
  inst.iconCircle->setFill(colorSpecFromRole(call || a.quiet ? ColorRole::Fill2 : ColorRole::Accent));
  inst.icon->setColor(call || a.quiet ? liveLabel() : colorSpecFromRole(ColorRole::OnAccent));
  // A timed activity with no status (a recording) shows its elapsed time there (rulebook: title + status).
  const std::string status = a.subtitle.empty() && a.since.has_value() ? elapsedText(*a.since) : a.subtitle;
  inst.subtitle->setText(status);
  inst.subtitle->setVisible(!status.empty());
  inst.progress->setVisible(a.progress.has_value());
  if (a.progress.has_value()) {
    inst.progress->setProgress(std::clamp(*a.progress, 0.0F, 1.0F));
  }
  inst.action->setVisible(!a.actionGlyph.empty());
  inst.action->setCustomPalette(
      a.actionDestructive  ? destructivePalette(inst.action)
          : a.actionGood ? filledPalette(inst.action, ColorRole::Success)
                         : livePalette()
  );
  if (!a.actionGlyph.empty()) {
    inst.action->setGlyph(a.actionGlyph);
    inst.action->accessibleState().name = liveActionName(a.actionGlyph);
  }
  inst.secondary->setVisible(!a.secondaryGlyph.empty());
  inst.secondary->setCustomPalette(a.secondaryDestructive ? destructivePalette(inst.secondary) : livePalette());
  if (!a.secondaryGlyph.empty()) {
    inst.secondary->setGlyph(a.secondaryGlyph);
    inst.secondary->accessibleState().name = liveActionName(a.secondaryGlyph);
  }
  inst.third->setVisible(!a.thirdGlyph.empty());
  if (!a.thirdGlyph.empty()) {
    inst.third->setGlyph(a.thirdGlyph);
    inst.third->accessibleState().name = liveActionName(a.thirdGlyph);
  }
  inst.meter->setVisible(a.levels.has_value());
  inst.meter->setParticipatesInLayout(a.levels.has_value());
  if (a.levels.has_value()) {
    placeLevels(inst, *a.levels);
  }
  inst.textAction->setVisible(a.textAction.has_value());
  inst.textAction->setParticipatesInLayout(a.textAction.has_value());
  float textAction = 0.0F;
  if (a.textAction.has_value()) {
    inst.textAction->setText(a.textAction->label);
    inst.textAction->setCustomPalette(a.textAction->primary ? accentPalette() : livePalette());
    inst.textAction->layout(renderer);
    textAction = inst.textAction->width() + Tokens::componentIslandGroupGap;
  }
  inst.transport->setVisible(a.transport.has_value());
  inst.transport->setParticipatesInLayout(a.transport.has_value());
  if (a.transport.has_value()) {
    inst.speed->setText(a.transport->speed);
    inst.pause->setGlyph(a.transport->paused ? "media-play" : "media-pause");
    inst.pause->accessibleState().name = liveActionName(a.transport->paused ? "media-play" : "media-pause");
    inst.speed->layout(renderer);
    inst.speedBalance->setMinWidth(inst.speed->width());
  }
  // The text takes what the icon, the bar, the buttons, the level and their gaps leave.
  const bool showBar = inst.progress->visible();
  const int buttons = (a.actionGlyph.empty() ? 0 : 1) + (a.secondaryGlyph.empty() ? 0 : 1) + (a.thirdGlyph.empty() ? 0 : 1);
  const float meter = a.levels.has_value()
      ? static_cast<float>(2 * inst.meterBar.size() - 1) * kMeterBar + Tokens::componentIslandGroupGap
      : 0.0F;
  const float liveFixed = 2.0F * kPadding + kIcon + static_cast<float>(1 + buttons) * Tokens::componentIslandGroupGap
      + static_cast<float>(buttons) * kButton + meter + textAction;
  inst.title->setMaxWidth(std::max(0.0F, inst.liveWidth - liveFixed));
  inst.subtitle->setMaxWidth(std::max(0.0F, inst.liveWidth - liveFixed));
  inst.title->layout(renderer);
  inst.subtitle->layout(renderer);
  {
    const float w = inst.liveWidth;
    inst.faceWidth[static_cast<std::size_t>(Face::Live)] = w;
    inst.title->setMaxWidth(w - liveFixed);
    inst.subtitle->setMaxWidth(w - liveFixed);
    const float column = Tokens::typeHeadline.line + (inst.subtitle->visible() ? Tokens::typeFootnote.line : 0.0F)
        + (showBar ? 2.0F * kProgressHeight : 0.0F);
    // The controls are a second row under the first, which keeps its height.
    inst.faceHeight[static_cast<std::size_t>(Face::Live)] =
        a.transport.has_value() ? kHeight + kButton + kPadding : ceil4(2.0F * kPadding + column);
  }

  // Media hover face.
  const std::string trackTitle = player.has_value() ? (!player->title.empty() ? player->title : player->identity) : "";
  inst.hoverTitle->setText(trackTitle);
  std::string byline = player.has_value() ? joinedArtists(player->artists) : "";
  if (player.has_value() && !player->album.empty()) {
    byline += (byline.empty() ? "" : " · ") + player->album;
  }
  inst.hoverArtist->setText(byline);
  inst.hoverArtist->setVisible(!byline.empty());
  inst.playPause->setGlyph(playing ? "media-pause" : "media-play");
  inst.playPause->accessibleState().name = liveActionName(playing ? "media-pause" : "media-play");
  inst.hoverStatus->setVisible(resting);
  if (resting) {
    inst.hoverStatus->accessibleState().name = m_activity->title;
    inst.hoverStatus->setGlyph(m_activity->glyph);
    inst.hoverStatus->setGlyphColor(colorSpecFromRole(ColorRole::Warning));
  }
  const float textMax = std::max(
      60.0F, inst.liveWidth - hoverFixed() - (resting ? kHoverButton + kHoverButtonGap : 0.0F)
  );
  inst.hoverTitle->setMaxWidth(textMax);
  inst.hoverArtist->setMaxWidth(textMax);
  inst.hoverTitle->layout(renderer);
  inst.hoverArtist->layout(renderer);
  syncHoverProgress(inst);
  inst.faceWidth[static_cast<std::size_t>(Face::HoverMedia)] = inst.liveWidth;
  inst.faceHeight[static_cast<std::size_t>(Face::HoverMedia)] = static_cast<float>(kBannerHeight);

  // Idle hover face.
  inst.idleTime->setText(clockTime());
  inst.idleDate->setText(fullDateText(nepaliCalendar()));
  std::string event;
  if (m_calendar != nullptr && m_calendar->enabled() && m_calendar->hasData()) {
    const auto now = std::chrono::system_clock::now();
    const CalendarEvent* next = nullptr;
    for (const CalendarEvent& e : m_calendar->snapshot().events) {
      if (e.end > now && (next == nullptr || e.start < next->start)) {
        next = &e;
      }
    }
    if (next != nullptr) {
      event = next->title;
      if (!next->allDay) {
        const std::string format = m_config != nullptr ? localeSettings(m_config->config()).timeFormat : "%H:%M";
        event = formatLocalUnixTime(std::chrono::system_clock::to_time_t(next->start), format) + "  " + event;
      }
    }
  }
  inst.idleEvent->setText(event);
  inst.idleEvent->setVisible(!event.empty());
  inst.idleTime->layout(renderer);
  inst.idleDate->setMaxWidth(kIdleTextMax);
  inst.idleEvent->setMaxWidth(kIdleTextMax);
  inst.idleDate->layout(renderer);
  inst.idleEvent->layout(renderer);
  inst.faceWidth[static_cast<std::size_t>(Face::HoverIdle)] = 32.0F + 12.0F + inst.idleTime->width()
      + std::max(inst.idleDate->width(), event.empty() ? 0.0F : inst.idleEvent->width());

  // OSD face.
  if (m_osd.has_value()) {
    inst.osdGlyph->setGlyph(m_osd->icon);
    // An off state (Caps Lock Off, muted) reads secondary, as the level OSD's empty track does.
    const ColorSpec osdText = m_osd->inactive ? liveLabel2() : liveLabel();
    inst.osdGlyph->setColor(osdText);
    inst.osdValue->setColor(osdText);
    inst.osdValue->setText(m_osd->value.empty() && m_osd->showProgress ? std::to_string(static_cast<int>(std::lround(std::clamp(m_osd->progress, 0.0F, 1.0F) * 100.0F))) + "%" : m_osd->value);
    inst.osdBar->setVisible(m_osd->showProgress);
    const float osdTarget = std::clamp(m_osd->progress, 0.0F, 1.0F);
    if (inst.osdAnimId != 0 && inst.animations.retarget(inst.osdAnimId, osdTarget)) {
      // A running spring keeps its velocity.
    } else {
      auto* instPtr = &inst;
      inst.osdAnimId = inst.animations.animateSpatial(
          inst.osdProgress, osdTarget,
          Style::spring(Tokens::springSnap),
          [instPtr](float v) {
            instPtr->osdProgress = v;
            instPtr->osdBar->setProgress(std::clamp(v, 0.0F, 1.0F));
            instPtr->surface->requestRedraw();
          },
          [instPtr] { instPtr->osdAnimId = 0; }, &inst
      );
    }
  }
  {
    // A level OSD keeps its fixed width; a text OSD hugs glyph and text and ellipsizes at the expanded width.
    float osdW = static_cast<float>(kOsdWidth);
    const bool textOnly = m_osd.has_value() && !m_osd->showProgress;
    const bool undo = m_osd.has_value() && static_cast<bool>(m_osd->undo);
    inst.osdUndo->setVisible(undo);
    inst.osdUndo->setParticipatesInLayout(undo);
    // Undo sits as far from the capsule's end as from its top and bottom.
    const float endPad = undo ? (kOsdHeight - Tokens::componentButtonHeightS) * 0.5F : Tokens::spaceP16;
    static_cast<Flex*>(inst.faceNode[static_cast<std::size_t>(Face::Osd)])->setPadding(0.0F, endPad, 0.0F, Tokens::spaceP12);
    const float undoWidth =
        undo ? Tokens::spaceP12 + static_cast<Node*>(inst.osdUndo)->measure(renderer, {}).width : 0.0F;
    const float osdFixed = Tokens::spaceP12 + endPad + Tokens::componentIslandIcon + Tokens::spaceP12 + undoWidth;
    inst.osdValue->setMaxWidth(textOnly ? std::max(0.0F, inst.liveWidth - osdFixed) : 0.0F);
    if (textOnly) {
      inst.osdValue->layout(renderer);
      osdW = std::min(osdFixed + inst.osdValue->width(), inst.liveWidth);
    }
    inst.faceWidth[static_cast<std::size_t>(Face::Osd)] = osdW;
  }
  inst.faceHeight[static_cast<std::size_t>(Face::Osd)] = kOsdHeight;

  // Banner face.
  const bool fillBanner = syncBannerSwap(inst);
  if (fillBanner) {
    for (std::size_t i = 0; i < inst.bannerActions.size(); ++i) {
      Button* button = inst.bannerActions[i];
      const bool on = i < m_banner->actions.size();
      button->setVisible(on);
      if (on) {
        const auto& [key, label] = m_banner->actions[i];
        button->setText(
            key == kCopyCodeAction && m_copiedBanner == m_banner->id ? i18n::tr("notifications.copy-code.copied") : label
        );
      }
    }
    inst.bannerActionRow->setVisible(!m_banner->actions.empty());
    const ReplyPhase reply = m_reply.id == m_banner->id && m_reply.inst == &inst ? m_reply.phase : ReplyPhase::Off;
    const auto show = [&inst](Node* part, bool on) {
      if (on && !part->visible()) {
        fadeInReplyPart(*part, &inst.animations);
      }
      part->setVisible(on);
    };
    show(inst.bannerButtons, reply == ReplyPhase::Off);
    show(inst.bannerReplyField, reply == ReplyPhase::Typing);
    show(inst.bannerReplyNote, reply == ReplyPhase::Sent || reply == ReplyPhase::Failed);
    if (reply == ReplyPhase::Sent || reply == ReplyPhase::Failed) {
      const bool sent = reply == ReplyPhase::Sent;
      inst.bannerReplyNoteGlyph->setGlyph(sent ? "check" : "alert-circle");
      inst.bannerReplyNoteGlyph->setColor(colorSpecFromRole(sent ? ColorRole::AccentText : ColorRole::DangerText));
      inst.bannerReplyNoteLabel->setText(i18n::tr(sent ? "notifications.inline-reply.sent" : "notifications.inline-reply.failed"));
    }
    inst.bannerTitle->setText(m_banner->title);
    inst.bannerBody->setText(m_banner->body);
    inst.bannerBody->setVisible(!m_banner->body.empty());
    inst.bannerProgressRow->setVisible(m_banner->progress.has_value());
    inst.bannerProgress->setProgress(m_banner->progress.value_or(0.0F));
    inst.bannerApp->setText(
        m_banner->count > 1
            ? i18n::tr("notifications.app-messages", "app", m_banner->appName, "count", std::to_string(m_banner->count))
            : m_banner->appName
    );
    // In the row the banner takes the clock's place, and a few in a line keep it for a while: the time stays in sight.
    inst.bannerTime->setText(inLane(inst) ? m_banner->time : clockTime());
    inst.bannerTime->setColor(inLane(inst) ? liveLabel2() : liveLabel());
  }
  if (fillBanner) {
    const BannerItem& b = *m_banner;
    const std::string key = std::to_string(b.id) + "|" + b.icon + "|" + b.desktopEntry + "|" + std::to_string(b.imageData.hash()) +
        (b.danger ? "|critical" : "");
    if (inst.bannerIconKey != key) {
      inst.bannerCircle->setFill(colorSpecFromRole(b.danger ? ColorRole::Danger : ColorRole::Accent));
    }
    if (b.danger && inst.bannerIconKey != key) {
      // A critical banner shows the alert tile in place of the app's icon.
      inst.bannerGlyph->setGlyph("alert-triangle");
      inst.bannerImage->setVisible(false);
      inst.bannerCircle->setVisible(true);
      inst.bannerIconKey = key;
    } else if (inst.bannerIconKey != key) {
      // Same download cache as the media art; the island refreshes when the file lands.
      const NotificationIconRemote remote{
          .http = m_http, .pending = &m_pendingArt, .onReady = refresher(), .lifetime = std::weak_ptr<void>(m_alive)
      };
      const NotificationIconResult icon = loadNotificationIcon(
          *inst.bannerImage, renderer,
          {.raw = b.imageData.has_value() ? &*b.imageData : nullptr, .icon = b.icon, .desktopEntry = b.desktopEntry},
          &m_iconResolver, {.targetSize = static_cast<int>(kBannerGlyph)}, &remote
      );
      // A shell glyph is the symbol in the accent circle; else the bell.
      inst.bannerGlyph->setGlyph(icon.glyph);
      const bool ok = icon.loaded;
      const bool pending = icon.pending;
      inst.bannerImage->setVisible(ok);
      inst.bannerCircle->setVisible(!ok);
      if (ok || !pending) {
        inst.bannerIconKey = key;
      }
    }
  }
  // A banner that closes in the corner keeps its size until it is gone.
  if (fillBanner || (!m_banner.has_value() && !inst.cornerRest)) {
    const float fixed = 2.0F * kBannerPad + kBannerGlyph + kHoverGap;
    if (m_banner.has_value() && inst.bannerBody->visible()) {
      inst.bannerBody->setMaxWidth(std::max(0.0F, inst.liveWidth - fixed));
      (void)showNewestLines(*inst.bannerBody, m_banner->body, renderer);
    }
    for (Label* label : {inst.bannerTitle, inst.bannerBody}) {
      label->setMaxWidth(std::max(0.0F, inst.liveWidth - fixed));
      label->layout(renderer);
    }
    inst.bannerTime->layout(renderer);
    inst.bannerApp->setMaxWidth(std::max(0.0F, inst.liveWidth - fixed - inst.bannerTime->width() - kCaptionGap));
    inst.bannerApp->layout(renderer);
    // Concept C: a banner is always the expanded width.
    const float w = inst.liveWidth;
    inst.faceWidth[static_cast<std::size_t>(Face::Banner)] = w;
    inst.bannerTitle->setMaxWidth(w - fixed);
    inst.bannerBody->setMaxWidth(w - fixed);
    inst.bannerApp->setMaxWidth(w - fixed - inst.bannerTime->width() - kCaptionGap);
    const float body = inst.bannerBody->visible() ? std::min(2.0F * Tokens::typeFootnote.line, inst.bannerBody->height()) : 0.0F;
    const float progress = m_banner.has_value() && m_banner->progress.has_value() ? progressRow() : 0.0F;
    const float actions = m_banner.has_value() && !m_banner->actions.empty() ? kActionTop + kActionHeight : 0.0F;
    inst.faceHeight[static_cast<std::size_t>(Face::Banner)] =
        ceil4(2.0F * kBannerPad + Tokens::typeCaption.line + Tokens::typeHeadline.line + body + progress + actions);
  }

  layoutPrivacy(inst, renderer);

  for (std::size_t i = 1; i < kFaceCount; ++i) {
    const Rect r = cardRect(inst, static_cast<Face>(i));
    inst.faceNode[i]->setSize(r.w, r.h);
    inst.faceNode[i]->layout(renderer);
  }
  // Out of the banner's flex layout: laid out here, in the top trailing corner of the card.
  inst.bannerClose->layout(renderer);
  inst.bannerClose->setPosition(
      inst.faceNode[static_cast<std::size_t>(Face::Banner)]->width() - Tokens::sizeControlS - kCloseInset, kCloseInset
  );
  inst.to = faceRect(inst, inst.morph.shown());
  if (inst.reveal >= 1.0F) {
    inst.from = inst.to;
  }
  // The text just gave a new banner its size: it opens from 0.92 of that, not of the last one's.
  const bool starts = std::exchange(inst.cornerStart, false);
  const bool opens = starts && inst.reveal == 0.0F && !inst.morph.settled();
  if (opens) {
    inst.from = inst.cur = faceRect(inst, Face::Rest);
    inst.cardOpen = false;
  }
  // A card that slides in has its size before it is in sight.
  syncDsk(inst, !starts || opens, !inst.morph.settled() && !opens);
  if (starts && inst.slide == Instance::Slide::In) {
    // Its width is known only now. A pixel stays on the output: a surface out of sight gets no frames.
    applyBannerOffset(inst, bannerLimit(inst));
    springSlide(inst, 0.0);
    inst.slideStarts = true;
  }
  rowsChanged();
}

bool LiveActivityIsland::prepareRestChange(Instance& inst, const std::array<RestPart, kRestParts>& before, bool lane, bool newSong) {
  bool changed = newSong;
  for (RestPart& part : inst.restParts) {
    const bool shown = part.node->visible();
    changed = changed || shown != part.shown;
    part.shown = shown;
  }
  const bool restShown = inst.morph.shown() == Face::Rest && inst.morph.from() == Face::Rest && inst.reveal >= 1.0F;
  if (changed && (!inst.restLaidOut || lane || !restShown || restHidden(inst))) {
    endRestChange(inst);
    return false;
  }
  if (changed) {
    for (std::size_t i = 0; i < kRestParts; ++i) {
      RestPart& part = inst.restParts[i];
      const RestPart& was = before[i];
      part.leaving = !part.shown && was.fromOpacity > 0.0F;
      part.fromX = was.fromX;
      part.fromY = was.fromY;
      part.fromOpacity = was.fromOpacity;
      part.fromScale = was.fromScale;
    }
  } else if (inst.restChangeId == 0) {
    return false;
  }
  // The part setters above hid the leaving parts; they stay drawn until the change ends.
  for (RestPart& part : inst.restParts) {
    part.node->setParticipatesInLayout(!part.leaving);
    if (part.leaving) {
      part.node->setVisible(true);
    }
  }
  return changed;
}

void LiveActivityIsland::startRestChange(Instance& inst, float lastRestWidth) {
  // The compositor's clip keeps its px/s over a new width; so does the content, on the same span.
  const float pxPerSec = inst.restChangeId != 0 ? inst.animations.velocity(inst.restChangeId) * inst.restSpan : 0.0F;
  const float drawnWidth = inst.restChangeId != 0 ? lastRestWidth - inst.restSpan * (1.0F - inst.restChange) : lastRestWidth;
  inst.restSpan = inst.restWidth - drawnWidth;
  const float velocity = std::abs(inst.restSpan) >= 1.0F ? pxPerSec / inst.restSpan : 0.0F;
  const bool grow = inst.restWidth > lastRestWidth;
  inst.animations.cancel(inst.restChangeId);
  inst.restChange = 0.0F;
  auto* instPtr = &inst;
  const auto setter = [this, instPtr](float value) {
    instPtr->restChange = value;
    applyRestChange(*instPtr);
    tellBar(*instPtr);
    instPtr->surface->requestRedraw();
  };
  const auto done = [this, instPtr] {
    instPtr->restChangeId = 0;
    endRestChange(*instPtr);
    syncBarShapes(*instPtr);
  };
  inst.restChangeId = inst.animations.animateSpring(0.0F, 1.0F, revealSpring(grow), setter, done, &inst, velocity);
}

// P7a (7.6): a part in both states slides from where it was drawn, a leaving one fades out at its old place within a
// quarter of the travel and shrinks to 0.92, an arriving one fades in from 50 % of the travel and moves with its nearest
// neighbour in both states (the next part, else the previous one), so the gaps are final throughout. Reduced motion
// fades only.
void LiveActivityIsland::applyRestChange(Instance& inst) {
  if (inst.restChangeId == 0) {
    return;
  }
  const float t = inst.restChange;
  const float tc = std::clamp(t, 0.0F, 1.0F);
  const bool move = MotionService::instance().enabled() && !MotionService::instance().reduced();
  const Node* root = inst.sceneRoot.get();
  const auto staying = [&](std::size_t i) {
    const RestPart& part = inst.restParts[i];
    return part.shown && !part.leaving && part.fromOpacity > 0.0F;
  };
  std::array<std::pair<float, float>, kRestParts> offset{};
  for (std::size_t i = 0; i < kRestParts; ++i) {
    if (staying(i)) {
      const RestPart& part = inst.restParts[i];
      const auto [px, py] = scenePlace(part.node->parent(), root);
      offset[i] = {(part.fromX - px - part.node->x()) * (1.0F - t), (part.fromY - py - part.node->y()) * (1.0F - t)};
    }
  }
  const auto neighbour = [&](std::size_t i) -> std::pair<float, float> {
    for (std::size_t j = i + 1; j < kRestParts; ++j) {
      if (staying(j)) {
        return offset[j];
      }
    }
    for (std::size_t j = i; j-- > 0;) {
      if (staying(j)) {
        return offset[j];
      }
    }
    return {0.0F, 0.0F};
  };
  // The music stands at the pill's leading edge and its waveform beside the clock: each keeps to its own end while the
  // pill takes its width, and a new title comes once it has the room.
  const float side = Style::rtl() ? -1.0F : 1.0F;
  const float leading = inLane(inst) ? 0.0F : side * inst.restSpan * 0.5F * (1.0F - t);
  const bool musicStays = staying(0);
  const float beside = neighbour(0).first;
  const float music = musicStays ? offset[0].first : leading;
  // How far the title still reaches past its gap to the waveform.
  const float pressed = move && inst.restSpan > 0.0F && !inLane(inst) ? std::max(0.0F, side * (music - beside)) : 0.0F;
  const float fits = std::clamp(1.0F - pressed / Style::spaceSm, 0.0F, 1.0F);
  inst.mediaTitle->setOpacity(
      inst.titleFrom >= 1.0F ? (musicStays ? 1.0F : fits)
                             : std::max(inst.titleFrom * (1.0F - tc), std::min(fits, std::clamp((tc - 0.5F) / 0.4F, 0.0F, 1.0F)))
  );
  float bars = 0.0F;
  if (move && !inLane(inst)) {
    // Leaving music is gone at a quarter of the travel; until then its waveform goes along with the clock.
    const float out = std::clamp(t, 0.0F, 0.25F);
    bars = inst.restParts[0].shown ? beside - music
                                   : inst.barsFrom - beside * out / (1.0F - out) + side * inst.restSpan * 0.5F * out;
  }
  inst.bars->setTranslation(bars, 0.0F);
  for (std::size_t i = 0; i < kRestParts; ++i) {
    const RestPart& part = inst.restParts[i];
    Node* node = part.node;
    float opacity = 1.0F;
    float scale = 1.0F;
    auto [dx, dy] = offset[i];
    if (part.leaving) {
      const float out = std::clamp(tc * 4.0F, 0.0F, 1.0F);
      opacity = part.fromOpacity * (1.0F - out);
      scale = part.fromScale + (kFaceScale - part.fromScale) * out;
      const auto [px, py] = scenePlace(node->parent(), root);
      node->setPosition(part.fromX - px, part.fromY - py);
      if (i == 0 && !inLane(inst)) {
        dx = -side * inst.restSpan * 0.5F * t; // its edge moves in under it
      }
    } else if (!part.shown) {
      continue;
    } else if (part.fromOpacity <= 0.0F) {
      opacity = std::clamp((tc - 0.5F) / 0.3F, 0.0F, 1.0F);
      scale = kFaceScale + (1.0F - kFaceScale) * opacity;
      std::tie(dx, dy) = neighbour(i);
      if (i == 0 && !inLane(inst)) {
        dx = leading;
      }
    } else {
      const float in = std::clamp(tc / 0.3F, 0.0F, 1.0F);
      opacity = part.fromOpacity + (1.0F - part.fromOpacity) * in;
      scale = part.fromScale + (1.0F - part.fromScale) * in;
    }
    node->setTranslation(move ? dx : 0.0F, move ? dy : 0.0F);
    node->setOpacity(opacity);
    node->setTransformOrigin(node->width() * 0.5F, node->height() * 0.5F);
    node->setScale(move ? scale : 1.0F);
  }
}

void LiveActivityIsland::endRestChange(Instance& inst) {
  inst.animations.cancel(inst.restChangeId);
  inst.restChangeId = 0;
  inst.restChange = 1.0F;
  inst.titleFrom = 1.0F;
  inst.mediaTitle->setOpacity(1.0F);
  inst.bars->setTranslation(0.0F, 0.0F);
  for (RestPart& part : inst.restParts) {
    if (part.leaving) {
      part.node->setVisible(part.shown);
      part.leaving = false;
    }
    part.node->setParticipatesInLayout(true);
    part.node->setTranslation(0.0F, 0.0F);
    part.node->setOpacity(1.0F);
    part.node->setScale(1.0F);
  }
  if (inst.surface != nullptr) {
    inst.surface->requestRedraw();
  }
}

void LiveActivityIsland::applyReveal(Instance& inst, float reveal) {
  inst.reveal = reveal;
  if (inst.material == nullptr || inst.sceneRoot == nullptr) {
    return;
  }
  // A morph change resizes the faces once; the per-frame sizes below are frame-only, so they start no layout.
  for (std::size_t i = 1; i < kFaceCount; ++i) {
    const Rect r = cardRect(inst, static_cast<Face>(i));
    inst.faceNode[i]->setSize(r.w, r.h);
  }
  const float t = std::clamp(reveal, 0.0F, 1.0F);
  // Reduced motion: the size jumps and only the content cross-fades. The size follows the unclamped spring (overshoot).
  const float sizeT = MotionService::instance().enabled() ? reveal : 1.0F;
  const float maxW = surfaceWidth(inst);
  const float maxH = surfaceHeight(inst);
  // Mirror on: the compositor's own clip curve; else a lerp on the shell's spring.
  const auto& ms = inst.morph.shape();
  const bool follow = inst.dsk != nullptr && !inst.morph.settled();
  const auto at = [&](std::size_t i, float from, float to) {
    return follow ? static_cast<float>(ms[i].value()) : lerp(from, to, sizeT);
  };
  const float cw = std::clamp(std::round(at(2, inst.from.w, inst.to.w)), 1.0F, maxW);
  const float ch = std::clamp(std::round(at(3, inst.from.h, inst.to.h)), 1.0F, maxH);
  const Rect cur{
      .x = std::clamp(std::round(at(0, inst.from.x, inst.to.x)), 0.0F, maxW - cw),
      .y = std::clamp(std::round(at(1, inst.from.y, inst.to.y)), 0.0F, maxH - ch),
      .w = cw,
      .h = ch,
      .radius = std::max(0.0F, at(4, inst.from.radius, inst.to.radius)),
  };
  inst.cur = cur;
  tellBar(inst);
  const Rect restR = faceRect(inst, Face::Rest);

  // When the compositor draws the glass, the fills span the surface and its clip morphs them; otherwise (no glass,
  // Reduce Transparency) the fills are the island. Lane glass: the compositor clips nothing, so each fill is its shape.
  const bool lane = laneGlass(inst);
  const Rect box = inst.compositorTint && !lane ? Rect{0.0F, 0.0F, maxW, maxH, cur.radius} : cur;
  const Rect pillBox = lane ? restR : box;
  for (const auto& [fill, b] : {std::pair{inst.material, pillBox}, std::pair{inst.tint, box}}) {
    fill->setPosition(b.x, b.y);
    fill->setFrameSize(b.w, b.h);
    fill->setRadius(b.radius);
  }
  // The pill material shows at rest; every other face sits on the live tint. In the lane the pill stays beside its card.
  inst.restMix = lerp(inst.restMixFrom, inst.morph.shown() == Face::Rest ? 1.0F : 0.0F, t);
  inst.presence.travel(
      static_cast<std::size_t>(inst.morph.shown()), t,
      inst.morph.shown() == Face::Rest ? Tokens::motionReturnFaceGate : Tokens::motionFaceGate
  );
  const float restMix = inst.restMix;
  const float pillMix = lane ? 1.0F : restMix;
  inst.material->setOpacity(pillMix);
  inst.tint->setOpacity(1.0F - restMix);
  const Rect ringR = lane ? restR : cur;
  inst.ring->setPosition(ringR.x, ringR.y);
  inst.ring->setFrameSize(ringR.w, ringR.h);
  inst.ring->setRadius(ringR.radius);
  inst.ring->setOpacity(pillMix);
  {
    // The style cuts the pill out at +offset, so the shadow node sits at the pill + offset.
    const auto offset = shadowDirectionOffset(shadowSettings(m_config->config()).direction);
    inst.shadow->setPosition(ringR.x + static_cast<float>(offset.x), ringR.y + static_cast<float>(offset.y));
  }
  inst.shadow->setFrameSize(ringR.w, ringR.h);
  inst.shadow->setRadius(ringR.radius);
  // With the elevation property the compositor draws the one shadow along the clip; the shell box is the fallback.
  const bool compositorShadow = inst.dsk != nullptr && inst.dsk->hasElevationProperty();
  inst.shadow->setOpacity(compositorShadow ? 0.0F : pillMix);

  for (std::size_t i = 0; i < kFaceCount; ++i) {
    const auto f = static_cast<Face>(i);
    Node* node = inst.faceNode[i];
    float opacity = inst.presence[i] * (f == Face::Banner ? inst.bannerSwap.text() : 1.0F);
    float scale = kFaceScale + (1.0F - kFaceScale) * opacity;
    if (lane && f == Face::Rest) {
      // The pill's own words stay.
      opacity = 1.0F;
      scale = 1.0F;
    }
    const Rect r = cardRect(inst, f);
    float moveX = 0.0F;
    float moveY = 0.0F;
    if (f != Face::Rest && !inst.morph.settled() && r.w > 0.0F && r.h > 0.0F) {
      // 7.4: a face stays inside the moving shape: on its centre and never larger than it.
      scale = std::min({scale, cur.w / r.w, cur.h / r.h});
      moveX = cur.x - r.x + (cur.w - r.w) * 0.5F;
      moveY = cur.y - r.y + (cur.h - r.h) * 0.5F;
    }
    node->setVisible(opacity > 0.0F);
    node->setOpacity(opacity);
    node->setTransformOrigin(node->width() * 0.5F, node->height() * 0.5F);
    node->setScale(MotionService::instance().enabled() ? scale : 1.0F);
    if (f == Face::Rest) {
      node->setPosition(
          std::round(
              restR.x + inst.restLead + (restR.w - inst.restLead - kRestPadding - node->width()) * 0.5F - pillBox.x
          ),
          std::round(restR.y + (inLane(inst) ? inst.restPadTop : (restR.h - node->height()) * 0.5F - 0.01F) - pillBox.y)
      );
    } else {
      node->setPosition(r.x + moveX - box.x, r.y + moveY - box.y);
    }
  }

  placeBannerPeeks(inst);

  // The pill follows the bar's auto-hide fade; an expanded face stays.
  const float shown = lerp(inst.space.restless ? 0.0F : inst.space.opacity, 1.0F, 1.0F - restMix);
  if (inst.dsk != nullptr) {
    // The compositor fades the whole surface, so the glass it draws for the pill fades with the content.
    inst.sceneRoot->setOpacity(1.0F);
    if (!inst.arriving && std::abs(shown - inst.dskOpacity) > 0.004F) {
      inst.dsk->set(DskSurfaceClient::Property::Opacity, {shown, 0.0, 0.0, 0.0});
      inst.dskOpacity = shown;
      inst.surface->requestRedraw();
    }
  } else {
    inst.sceneRoot->setOpacity(shown);
  }
  // A faded-out pill draws nothing at all; syncBarShapes and barsDrawn stop its loops (restHidden).
  inst.sceneRoot->setVisible(!restHidden(inst));
  if (lane) {
    syncLanePill(inst, shown > 0.01F && !restHidden(inst));
  }
  if (compositorShadow && (lane || (inst.morph.shown() == Face::Rest && !follow && reveal >= 1.0F))) {
    // At rest the pill follows the bar's auto-hide fade, and so does its shadow.
    const double level = kRestElevation * shown;
    if (std::abs(level - inst.dskLevel) > 0.004) {
      if (lane) {
        inst.pillShape->set(DskSurfaceClient::Property::Elevation, {level, 0.0, 0.0, 0.0});
      } else if (rowGlass(inst)) {
        inst.cardShape->set(DskSurfaceClient::Property::Elevation, {level, 0.0, 0.0, 0.0});
      } else {
        inst.dsk->set(DskSurfaceClient::Property::Elevation, {level, 0.0, 0.0, 0.0});
      }
      inst.dskLevel = level;
    }
  }

  const float k = inst.scale;
  const auto ix = static_cast<int>(cur.x * k);
  const auto iy = static_cast<int>(cur.y * k);
  const auto iw = std::max(1, static_cast<int>(cur.w * k));
  const auto ih = std::max(1, static_cast<int>(cur.h * k));
  // dsk shapes carry the glass. A dsk without shapes blurs its surface clip, so the region stays the whole surface
  // during a morph. Without dsk the card owner sends the pill.
  if (inst.dsk == nullptr) {
    if (shown <= 0.01F) {
      inst.surface->clearGlassCard();
    } else {
      inst.surface->setGlassCard(GlassCard{.rect = GlassRect::from({ix, iy, iw, ih}), .radius = cur.radius * k});
    }
  } else {
    std::vector<InputRect> blur = shown <= 0.01F || inst.cardShape != nullptr
        ? std::vector<InputRect>{}
        : std::vector<InputRect>{InputRect{0, 0, static_cast<int>(maxW * k), static_cast<int>(maxH * k)}};
    if (blur != inst.sentBlur) {
      if (blur.empty()) {
        inst.surface->clearBlurRegion();
      } else {
        inst.surface->setBlurRegion(blur);
      }
      inst.sentBlur = std::move(blur);
    }
  }
  std::vector<InputRect> input;
  if (shown >= 0.5F) {
    const auto box = [](const Rect& r) { return island_lane::Box{r.x, r.y, r.w, r.h}; };
    const bool cardOut =
        inst.morph.shown() != Face::Rest || (!inst.morph.settled() && inst.morph.from() != Face::Rest);
    for (const auto& b : island_lane::inputBoxes(
             box(cur), box(inst.to), lane ? std::optional{box(restR)} : std::nullopt, cardOut,
             !inLane(inst)                              ? (inst.space.bottom ? island_lane::Opens::Above : island_lane::Opens::Below)
                 : inst.space.lane == IslandLane::Right ? island_lane::Opens::Left
                                                        : island_lane::Opens::Right
         )) {
      const auto [x, y, w, h] = island_lane::inputPixels(b, k);
      if (w > 0 && h > 0) {
        input.push_back(InputRect{x, y, w, h});
      }
    }
  }
  if (input != inst.sentInput) {
    inst.surface->setInputRegion(input);
    inst.sentInput = std::move(input);
  }
  syncContentRegion(inst, shown > 0.01F, lane ? std::optional<Rect>{restR} : std::nullopt);
  // The rest node just took its place; a running rest change measures its parts from it.
  applyRestChange(inst);
  inst.surface->requestRedraw();
}

// The island draws only inside its morph box: a declared content region lets glass above the clear rest of the
// full-width surface (Control Center pieces) sample the cached backdrop instead of blurring live in every frame.
// The compositor animates the clip ahead of the shell's commits, so the box spans the whole morph, not one frame.
void LiveActivityIsland::syncContentRegion(Instance& inst, bool shown, std::optional<Rect> pill) const {
  if (inst.dsk == nullptr) {
    return;
  }
  std::vector<InputRect> rects;
  if (shown) {
    const float k = inst.scale;
    const auto add = [&](float x0, float y0, float x1, float y1) {
      const float pad = static_cast<float>(kShadowPad);
      const auto x = static_cast<int>(std::floor((x0 * k) - pad));
      const auto y = static_cast<int>(std::floor((y0 * k) - pad));
      rects.push_back(InputRect{x, y, static_cast<int>(std::ceil((x1 * k) + pad)) - x,
                                static_cast<int>(std::ceil((y1 * k) + pad)) - y});
    };
    const bool moving = !inst.morph.settled();
    const auto lo = [&](float a, float b, float c) { return moving ? std::min({a, b, c}) : c; };
    const auto hi = [&](float a, float b, float c) { return moving ? std::max({a, b, c}) : c; };
    const Rect& f = inst.from;
    const Rect& t = inst.to;
    const Rect& c = inst.cur;
    const float peeks = Tokens::componentNotificationStackOffset * static_cast<float>(bannerPeekCount(inst));
    add(lo(f.x, t.x, c.x), lo(f.y, t.y, c.y) - (inst.space.bottom ? peeks : 0.0F), hi(f.x + f.w, t.x + t.w, c.x + c.w),
        hi(f.y + f.h, t.y + t.h, c.y + c.h) + (inst.space.bottom ? 0.0F : peeks));
    if (pill.has_value()) {
      add(pill->x, pill->y, pill->x + pill->w, pill->y + pill->h);
    }
  }
  if (rects == inst.sentContent) {
    return;
  }
  if (inst.dsk->setContentRegion(m_wayland->compositor(), rects)) {
    inst.sentContent = std::move(rects);
  }
}

void LiveActivityIsland::animateReveal(Instance& inst, Face face, float velocity) {
  // The outgoing card is the last laid-out target: the model may already have dropped its content (m_osd).
  const Rect fromRect = inst.to;
  inst.leftRect[static_cast<std::size_t>(inst.morph.shown())] = fromRect;
  if (inst.space.end) {
    // With a full-width bar the other cards open here too, and keep the island's own morph.
    inst.cornerRest = face == Face::Rest ? inst.morph.shown() == Face::Banner
        : inst.morph.shown() == Face::Rest ? face == Face::Banner
                                           : inst.cornerRest;
    inst.cornerStart = inst.cornerRest && face == Face::Banner && atRest(inst);
  }
  const bool fromNothing = inst.cornerRest && (face == Face::Rest || inst.morph.shown() == Face::Rest);
  if (fromNothing && mirrored(inst) && !MotionService::instance().reduced()) {
    slideBanner(inst, face != Face::Rest);
    return;
  }
  inst.presence.begin();
  inst.restMixFrom = inst.restMix;
  inst.from = inst.cur;
  inst.reveal = 0.0F;
  auto* instPtr = &inst;
  const bool grow = face != Face::Rest;
  if (mirrored(inst)) {
    // One clock: shape, shadow and fade all start at the compositor's `started` frame (syncDsk).
    MorphHost host{*this, inst};
    const auto begun = inst.morph.begin(host, face, fromRect, revealSpring(grow, fromNothing));
    inst.to = faceRect(inst, face);
    if (!syncDsk(inst, true, begun.wasMoving)) {
      startMirror(inst, inst.to, grow, begun.wasMoving);
      inst.morph.startFadeNow();
    }
    inst.surface->requestRedraw();
    return;
  }
  if (!MotionService::instance().enabled()) {
    inst.animations.cancel(inst.morph.apply(Morph::Snap{face}).cancel);
    inst.to = faceRect(inst, face);
    syncDsk(inst, true, false);
    finishReveal(inst);
    applyReveal(inst, 1.0F);
    inst.surface->requestRedraw();
    return;
  }
  const auto setter = [this, instPtr](float value) { applyReveal(*instPtr, value); };
  auto id = std::make_shared<AnimationManager::Id>(0);
  const auto done = [this, instPtr, id] { driverDone(*instPtr, *id); };
  *id = inst.animations.animateSpring(0.0F, 1.0F, revealSpring(grow, fromNothing), setter, done, &inst, velocity);
  inst.animations.cancel(inst.morph.apply(Morph::Begin{face, fromRect, *id}).cancel);
  inst.to = faceRect(inst, face);
  inst.surface->requestRedraw();
}

// Banner swipe (island_banner_swipe.h): up or right, by pointer or two-finger scroll. An up dismissal settles on the
// collapse spring, a sideways one on page, both with the release velocity; anything else springs back.
namespace {
  constexpr const float& kPrivacyRow = Tokens::spaceP32;
  constexpr const float& kPrivacyRowGap = Tokens::spaceP8;

  ColorRole privacyRole(std::uint8_t kinds) {
    return island_privacy::leading(kinds) == island_privacy::Screen ? ColorRole::Danger : ColorRole::Accent;
  }

  const char* privacyGlyph(std::uint8_t kinds) {
    switch (island_privacy::leading(kinds)) {
    case island_privacy::Screen: return "screen-share";
    case island_privacy::Camera: return "camera";
    case island_privacy::Microphone: return "microphone";
    }
    return "microphone";
  }

  std::string privacyUses(std::uint8_t kinds) {
    std::string out;
    for (const auto& [kind, key] : {std::pair{island_privacy::Screen, "live-activity.privacy-screen"},
                                    std::pair{island_privacy::Camera, "live-activity.privacy-camera"},
                                    std::pair{island_privacy::Microphone, "live-activity.privacy-microphone"}}) {
      if ((kinds & kind) != 0) {
        out += out.empty() ? i18n::tr(key) : " · " + i18n::tr(key);
      }
    }
    return out;
  }
} // namespace

std::unique_ptr<Node> LiveActivityIsland::privacyFace(Instance& inst) {
  auto face = ui::column(
      {.align = FlexAlign::Stretch, .gap = kPrivacyRowGap, .paddingV = kBannerPad, .paddingH = kBannerPad, .width = inst.width}
  );
  for (std::size_t i = 0; i < inst.privacySlots.size(); ++i) {
    Instance::PrivacySlot& slot = inst.privacySlots[i];
    auto row = ui::row(
        {.align = FlexAlign::Center, .gap = Tokens::componentIslandGroupGap, .height = kPrivacyRow, .visible = false},
        ui::row(
            {
                .out = &slot.iconBg,
                .align = FlexAlign::Center,
                .justify = FlexJustify::Center,
                .fill = colorSpecFromRole(ColorRole::Accent),
                .radius = kPrivacyRow * 0.5F,
                .width = kPrivacyRow,
                .height = kPrivacyRow,
            },
            ui::glyph({
                .out = &slot.icon,
                .glyphSize = Tokens::componentIslandIcon,
                .color = colorSpecFromRole(ColorRole::OnAccent),
            })
        ),
        ui::column(
            {.align = FlexAlign::Stretch, .flexGrow = 1.0F},
            ui::label({
                .out = &slot.title,
                .fontSize = Tokens::typeHeadline.size,
                .fontWeight = static_cast<FontWeight>(Tokens::typeHeadline.weight),
                .color = liveLabel(),
                .maxLines = 1,
            }),
            ui::label({
                .out = &slot.detail,
                .fontSize = Tokens::typeFootnote.size,
                .color = liveLabel2(),
                .maxLines = 1,
            })
        ),
        ui::button({
            .out = &slot.stop,
            .text = i18n::tr("live-activity.privacy-stop"),
            .fontSize = Tokens::typeFootnote.size,
            .variant = ButtonVariant::Default,
            .radius = kActionHeight * 0.5F,
            .height = kActionHeight,
            .onClick = [this, instPtr = &inst, i] { stopPrivacyRow(*instPtr, i); },
        })
    );
    slot.title->setLineHeight(Tokens::typeHeadline.line);
    slot.detail->setLineHeight(Tokens::typeFootnote.line);
    slot.row = row.get();
    face->addChild(std::move(row));
  }
  return face;
}

void LiveActivityIsland::layoutPrivacy(Instance& inst, Renderer& renderer) {
  const std::size_t shown = std::min(inst.privacyRows.size(), inst.privacySlots.size());
  for (std::size_t i = 0; i < inst.privacySlots.size(); ++i) {
    Instance::PrivacySlot& slot = inst.privacySlots[i];
    slot.row->setVisible(i < shown);
    if (i >= shown) {
      continue;
    }
    const island_privacy::Row& row = inst.privacyRows[i];
    slot.stop->setCustomPalette(destructivePalette(slot.stop));
    slot.iconBg->setFill(colorSpecFromRole(privacyRole(row.kinds)));
    slot.icon->setGlyph(privacyGlyph(row.kinds));
    switch (row.owner) {
    case island_privacy::Owner::App:
    case island_privacy::Owner::LinkPhone: slot.title->setText(row.title); break;
    case island_privacy::Owner::Recorder: slot.title->setText(i18n::tr("live-activity.recording")); break;
    case island_privacy::Owner::More:
      slot.title->setText(i18n::tr("live-activity.privacy-more", "count", std::to_string(row.more)));
      break;
    }
    const std::string uses = privacyUses(row.kinds);
    slot.detail->setText(row.owner == island_privacy::Owner::LinkPhone ? "Link · " + uses : uses);
    slot.stop->setVisible(row.stoppable());
    slot.stop->layout(renderer);
    const float textW = inst.liveWidth - 2.0F * kBannerPad - kPrivacyRow - Tokens::componentIslandGroupGap
        - (row.stoppable() ? slot.stop->width() + Tokens::componentIslandGroupGap : 0.0F);
    for (Label* label : {slot.title, slot.detail}) {
      label->setMaxWidth(std::max(0.0F, textW));
      label->layout(renderer);
    }
  }
  inst.faceWidth[static_cast<std::size_t>(Face::Privacy)] = inst.liveWidth;
  const auto n = static_cast<float>(std::max<std::size_t>(shown, 1));
  inst.faceHeight[static_cast<std::size_t>(Face::Privacy)] =
      std::min(maxCardHeight(), ceil4(2.0F * kBannerPad + n * kPrivacyRow + (n - 1.0F) * kPrivacyRowGap));
}

void LiveActivityIsland::stopPrivacyRow(Instance& inst, std::size_t index) {
  if (index >= inst.privacyRows.size()) {
    return;
  }
  const island_privacy::Row& row = inst.privacyRows[index];
  if (row.owner == island_privacy::Owner::LinkPhone && m_privacyActions.stopRemote) {
    m_privacyActions.stopRemote(row.deviceId);
  } else if (row.owner == island_privacy::Owner::Recorder && m_privacyActions.stopRecording) {
    m_privacyActions.stopRecording();
  }
}

std::unique_ptr<Node> LiveActivityIsland::bannerActionRow(Instance& inst) {
  auto row = ui::row({.align = FlexAlign::Center, .gap = kActionGap});
  for (std::size_t i = 0; i < inst.bannerActions.size(); ++i) {
    // Equal pills; the first is the accent action, the others the island's fill_2 buttons.
    row->addChild(ui::button({
        .out = &inst.bannerActions[i],
        .text = std::string{},
        .fontSize = Tokens::typeFootnote.size,
        .variant = i == 0 ? ButtonVariant::Primary : ButtonVariant::Default,
        .radius = kActionHeight * 0.5F,
        .height = kActionHeight,
        .flexGrow = 1.0F,
        .visible = false,
        .onClick = [this, instPtr = &inst, i] { bannerAction(*instPtr, i); },
    }));
    if (i > 0) {
      inst.bannerActions[i]->setCustomPalette(livePalette());
    }
  }
  inst.bannerButtons = row.get();
  // The reply field and its Sent / Couldn't send note take the buttons' place (rulebook §9.2 banner reply).
  auto field = notificationReplyField({
      .input = &inst.bannerReplyInput,
      .onSend = [this](const std::string& text) { sendReply(text); },
      .onCancel = [this] { setReplyPhase(ReplyPhase::Off); },
  });
  field->setVisible(false);
  inst.bannerReplyField = field.get();
  auto note = ui::row(
      {.align = FlexAlign::Center, .gap = Tokens::spaceP8, .height = kActionHeight, .visible = false},
      ui::glyph({
          .out = &inst.bannerReplyNoteGlyph,
          .glyph = "check",
          .glyphSize = Tokens::sizeSymbol,
          .color = colorSpecFromRole(ColorRole::AccentText),
      }),
      ui::label({
          .out = &inst.bannerReplyNoteLabel,
          .fontSize = Tokens::typeFootnote.size,
          .color = liveLabel2(),
          .maxLines = 1,
      })
  );
  inst.bannerReplyNote = note.get();
  auto block = ui::column({.align = FlexAlign::Stretch, .visible = false});
  block->addChild(ui::node({.height = kActionTop}));
  block->addChild(std::move(row));
  block->addChild(std::move(field));
  block->addChild(std::move(note));
  inst.bannerActionRow = block.get();
  return block;
}

void LiveActivityIsland::bannerAction(Instance& inst, std::size_t index) {
  if (!drawsBanner(inst) || index >= m_banner->actions.size()) {
    return;
  }
  if (m_banner->actions[index].first == kInlineReplyKey) {
    startReply(inst);
    return;
  }
  if (m_banner->actions[index].first == kCopyCodeAction) {
    copyBannerCode();
    return;
  }
  const std::string key = m_banner->actions[index].first;
  const std::string token = m_wayland->requestActivationToken(inst.surface->wlSurface());
  const std::uint32_t id = takeBanner();
  if (key == kOpenLinkAction) {
    const Notification* notification = m_notifications != nullptr ? m_notifications->findNotification(id) : nullptr;
    if (const auto link = notification != nullptr ? notificationLink(*notification) : std::nullopt; link.has_value()) {
      (void)net::openInBrowser(link->url, token);
    }
    if (m_notifications != nullptr) {
      m_notifications->popupEnded(id);
    }
    return;
  }
  // A taken action closes the notification as Dismissed; one that could not run lets it end as the banner did.
  if (m_notifications != nullptr && !m_notifications->invokeAction(id, key, token, true)) {
    m_notifications->popupEnded(id);
  }
}

void LiveActivityIsland::copyBannerCode() {
  if (!m_banner.has_value() || m_clipboard == nullptr || m_notifications == nullptr) {
    return;
  }
  // The code is found again in the notification itself, so it never waits in the banner's state.
  const std::uint32_t id = m_banner->id;
  const Notification* notification = m_notifications->findNotification(id);
  if (notification == nullptr) {
    return;
  }
  if (auto code = notificationVerificationCode(*notification);
      code.has_value() && m_clipboard->copySecretText(std::move(code->code))) {
    m_copiedBanner = id;
    m_notifications->codeCopied(id);
    for (auto& own : m_instances) {
      own->surface->requestLayout();
    }
  }
}

void LiveActivityIsland::bannerDragStart(Instance& inst, float x, float y) {
  if (inst.morph.shown() != Face::Banner || inst.dsk == nullptr || !MotionService::instance().enabled()) {
    return;
  }
  if (!drawsBanner(inst)) {
    return;
  }
  inst.dragSpring.reset();
  inst.slide = Instance::Slide::None;
  inst.scrollEnd.stop();
  inst.dragBannerId = m_banner->card;
  inst.dragging = true;
  // A card caught on its way starts from where it is, along the axis it moves on, and the catch is no click.
  const bool caught = inst.dragAxis != BannerSwipeAxis::Undecided && std::abs(inst.dragOffset) >= 0.5F;
  inst.dragMoved = caught;
  if (!caught) {
    inst.dragAxis = BannerSwipeAxis::Undecided;
  }
  const float travel = caught ? bannerSwipeTravel(inst.dragOffset, bannerLimit(inst)) : 0.0F;
  const bool horizontal = inst.dragAxis == BannerSwipeAxis::Horizontal;
  inst.dragTravelX = horizontal ? travel : 0.0F;
  inst.dragTravelY = horizontal ? 0.0F : travel;
  inst.dragStartX = x - inst.dragTravelX;
  inst.dragStartY = y - inst.dragTravelY;
  inst.dragSpeed.clear();
  pushDragSpeed(inst, caught ? inst.dragOffset : 0.0F);
}

std::size_t LiveActivityIsland::bannerPeekCount(const Instance& inst) const {
  return inst.morph.shown() == Face::Banner ? std::min(m_queue.waiting(), inst.bannerPeeks.size()) : 0;
}

void LiveActivityIsland::placeBannerPeeks(Instance& inst) {
  const std::size_t waiting = bannerPeekCount(inst);
  syncPeekGlass(inst, waiting);
  const std::size_t count = inst.peekGlass.front().shape != nullptr ? 0 : waiting;
  const float step = Tokens::componentNotificationStackOffset;
  // A card swiped away vertically leaves the waiting ones where they are.
  const float swipe = inst.sceneRoot->y() / inst.scale;
  const Rect& r = inst.cur;
  for (std::size_t i = 0; i < inst.bannerPeeks.size(); ++i) {
    const auto [strip, card] = inst.bannerPeeks[i];
    strip->setVisible(i < count);
    if (i >= count) {
      continue;
    }
    const auto depth = static_cast<float>(i + 1);
    const float s = 1.0F - (1.0F - Tokens::componentNotificationStackScale) * depth;
    const float w = r.w * s;
    const float h = r.h * s;
    const float y = inst.space.bottom ? r.y - step * depth : r.y + r.h + step * (depth - 1.0F);
    strip->setPosition(r.x + (r.w - w) * 0.5F, y - swipe);
    strip->setFrameSize(w, step);
    // The edges come with the card and stay while its text changes to the next banner.
    strip->setOpacity(inst.presence[static_cast<std::size_t>(Face::Banner)]);
    card->setPosition(0.0F, inst.space.bottom ? 0.0F : step - h);
    card->setFrameSize(w, h);
    card->setRadius(std::min(r.radius * s, h * 0.5F));
  }
}

// P8: a waiting banner's card slides out from under the shown one, and back under it.
void LiveActivityIsland::syncPeekGlass(Instance& inst, std::size_t count) {
  if (inst.peekGlass.front().shape == nullptr) {
    return;
  }
  const double k = inst.scale;
  const auto clipOf = [k](const Rect& r) { return DskSurfaceClient::Value{r.x * k, r.y * k, r.w * k, r.h * k}; };
  const auto radiusOf = [k](const Rect& r) { return DskSurfaceClient::Value{r.radius * k, 0.0, 0.0, 0.0}; };
  const Rect card = faceRect(inst, inst.morph.shown());
  // The card at `s` of its size, its far edge `shift` px past the card's.
  const auto behind = [&inst](const Rect& r, float s, float shift) {
    Rect b{.w = r.w * s, .h = r.h * s};
    b.x = r.x + (r.w - b.w) * 0.5F;
    b.y = inst.space.bottom ? r.y - shift : r.y + r.h + shift - b.h;
    b.radius = std::min(r.radius * s, b.h * 0.5F);
    return b;
  };
  // Tucked in, it lies inside the card on every side, also while the two still move.
  const auto tucked = [&](const Rect& r) { return behind(r, 1.0F - 2.0F * kPeekTuck, -r.h * kPeekTuck); };
  const bool moves = MotionService::instance().enabled();
  for (std::size_t i = 0; i < inst.peekGlass.size(); ++i) {
    auto& peek = inst.peekGlass[i];
    const bool out = i < count;
    if (!out && !peek.clip.has_value()) {
      continue;
    }
    const Rect in = tucked(inst.cur.w * inst.cur.h < card.w * card.h ? inst.cur : card);
    if (!out && !peek.out && (*peek.clip)[2] <= in.w * k && (*peek.clip)[3] <= in.h * k) {
      continue;
    }
    const auto depth = static_cast<float>(i + 1);
    const Rect target = out ? behind(card, 1.0F - (1.0F - Tokens::componentNotificationStackScale) * depth,
                                     Tokens::componentNotificationStackOffset * depth)
                            : in;
    const DskSurfaceClient::Value clip = clipOf(target);
    if (peek.clip == clip && peek.out == out) {
      continue;
    }
    if (!moves) {
      peek.shape->set(DskSurfaceClient::Property::Clip, out ? clip : DskSurfaceClient::Value{});
      peek.shape->set(DskSurfaceClient::Property::Radius, radiusOf(target));
      peek.out = out;
      peek.clip = out ? std::optional(clip) : std::nullopt;
      continue;
    }
    if (!peek.clip.has_value()) {
      const Rect from = tucked(inst.cur);
      peek.shape->set(DskSurfaceClient::Property::Clip, clipOf(from));
      peek.shape->set(DskSurfaceClient::Property::Radius, radiusOf(from));
    }
    peek.out = out;
    peek.clip = clip;
    // With the card's own spring, so the stack keeps together while the card changes size.
    const auto curve = count > 0 ? DskSurfaceClient::Curve::SpringIslandExpand : DskSurfaceClient::Curve::SpringIslandCollapse;
    peek.shape->animate(
        DskSurfaceClient::Property::Clip, curve, clip,
        [instPtr = &inst, i](DskSurfaceClient::EndReason reason) {
          auto& ended = instPtr->peekGlass[i];
          if (reason == DskSurfaceClient::EndReason::Finished && !ended.out) {
            ended.shape->set(DskSurfaceClient::Property::Clip, {});
            ended.clip.reset();
            instPtr->surface->requestRedraw();
          }
        }
    );
    peek.shape->animate(DskSurfaceClient::Property::Radius, curve, radiusOf(target));
  }
}

float LiveActivityIsland::bannerLimit(const Instance& inst) const {
  const Rect banner = faceRect(inst, Face::Banner);
  if (inst.dragAxis != BannerSwipeAxis::Horizontal) {
    return -(banner.y + banner.h - 1.0F) * inst.scale;
  }
  const auto output = std::ranges::find_if(m_wayland->outputs(), [&inst](const auto& o) { return o.output == inst.output; });
  if (output == m_wayland->outputs().end()) {
    return banner.w * inst.scale;
  }
  // The surface's left edge on the output, from its anchor (islandAnchor) and margins (surfaceMargins).
  const auto outputW = static_cast<float>(output->logicalWidth);
  const float surfaceW = std::ceil(surfaceWidth(inst) * inst.scale);
  const std::uint32_t anchor = islandAnchor(inst.space);
  const auto margins = surfaceMargins(inst, inst.space);
  const float left = (anchor & LayerShellAnchor::Left) != 0 ? static_cast<float>(margins[3])
      : (anchor & LayerShellAnchor::Right) != 0           ? outputW - surfaceW - static_cast<float>(margins[1])
                                                          : (outputW - surfaceW) * 0.5F;
  return outputW - left - banner.x * inst.scale - 1.0F;
}

void LiveActivityIsland::applyBannerOffset(Instance& inst, float offset) {
  inst.dragOffset = offset;
  const bool horizontal = inst.dragAxis == BannerSwipeAxis::Horizontal;
  // proto: up, a row's card moves inside the surface (its top edge is the output's); sideways the card leaves the
  // surface, so the whole surface moves.
  const bool cardOnly = !horizontal && rowGlass(inst) && inst.morph.shown() == Face::Banner;
  const double surfaceOffset = cardOnly ? 0.0 : static_cast<double>(offset);
  inst.dsk->set(
      DskSurfaceClient::Property::Translate, {horizontal ? surfaceOffset : 0.0, horizontal ? 0.0 : surfaceOffset, 0.0, 0.0}
  );
  inst.sceneRoot->setPosition(0.0F, cardOnly ? offset : 0.0F);
  placeBannerPeeks(inst);
  if (cardOnly) {
    const double k = inst.scale;
    const Rect r = faceRect(inst, Face::Banner);
    inst.cardShape->set(DskSurfaceClient::Property::Clip, {r.x * k, r.y * k + offset, r.w * k, r.h * k});
  }
  inst.surface->requestRedraw();
}

bool LiveActivityIsland::bannerDragStale(const Instance& inst) const {
  return inst.morph.shown() != Face::Banner || !m_banner.has_value() || m_banner->card != inst.dragBannerId;
}

void LiveActivityIsland::bannerDragMove(Instance& inst, float x, float y) {
  // The pointer reports output-relative coordinates; the moving surface does not shift them.
  bannerDragTravel(inst, x - inst.dragStartX, y - inst.dragStartY);
}

void LiveActivityIsland::bannerDragTravel(Instance& inst, float dx, float dy) {
  if (!inst.dragging) {
    return;
  }
  if (bannerDragStale(inst)) {
    inst.dragging = false;
    startBannerSpring(inst, false, bannerDragSpeed(inst, InputClock::now));
    return;
  }
  inst.dragAxis = bannerSwipeAxis(inst.dragAxis, dx, dy);
  if (inst.dragAxis == BannerSwipeAxis::Undecided) {
    return;
  }
  inst.dragMoved = true;
  const float travel = inst.dragAxis == BannerSwipeAxis::Horizontal ? dx : dy;
  applyBannerOffset(inst, bannerSwipeOffset(travel, bannerLimit(inst)));
  pushDragSpeed(inst, inst.dragOffset);
}

void LiveActivityIsland::pushDragSpeed(Instance& inst, float offset) {
  inst.dragAt = InputClock::now;
  inst.dragSpeed.push(offset, inst.dragAt);
}

float LiveActivityIsland::bannerDragSpeed(const Instance& inst, std::uint32_t at) {
  return static_cast<float>(std::clamp(inst.dragSpeed.velocity(at), -4000.0, 4000.0));
}

void LiveActivityIsland::bannerDragEnd(Instance& inst, std::uint32_t at) {
  inst.scrollEnd.stop();
  if (!inst.dragging) {
    return;
  }
  inst.dragging = false;
  if (!inst.dragMoved) {
    return;
  }
  const float speed = bannerDragSpeed(inst, at);
  startBannerSpring(inst, !bannerDragStale(inst) && bannerSwipeDismisses(inst.dragOffset, speed, bannerLimit(inst)), speed);
}

// A two-finger scroll over the banner drags it as a finger would, whatever the natural scrolling setting: the travel
// follows the fingers (axis_relative_direction). The drag releases when no scroll event came for kScrollEnd.
bool LiveActivityIsland::bannerScroll(Instance& inst, const InputArea::PointerData& d) {
  if (d.axisSource != kAxisSourceFinger) {
    return false;
  }
  if (!inst.dragging) {
    bannerDragStart(inst, 0.0F, 0.0F);
    if (!inst.dragging) {
      return false;
    }
  }
  const float fingers = static_cast<float>(inst.axisInverted ? -d.axisValue : d.axisValue);
  (d.axis == kAxisHorizontal ? inst.dragTravelX : inst.dragTravelY) += fingers;
  bannerDragTravel(inst, inst.dragTravelX, inst.dragTravelY);
  auto* instPtr = &inst;
  inst.scrollEnd.start(kScrollEnd, [this, instPtr] {
    // The fingers left at the last event; the wait since then is no rest.
    bannerDragEnd(*instPtr, instPtr->dragAt);
    // No click follows a scroll: the next click must not be taken for the end of a drag.
    instPtr->dragMoved = false;
  });
  return true;
}

// The close button shows while the pointer is over the banner, and always on a critical one.
void LiveActivityIsland::syncBannerClose(Instance& inst, bool animate) {
  const bool on = m_banner.has_value() && (inst.bannerHover || m_banner->rank != BannerRank::Normal);
  if (inst.bannerClose == nullptr || std::exchange(inst.bannerCloseOn, on) == on) {
    return;
  }
  Node* close = inst.bannerClose;
  Node* time = inst.bannerTime;
  inst.animations.cancelForOwner(close);
  if (!animate) {
    close->setOpacity(on ? 1.0F : 0.0F);
    close->setVisible(on);
    time->setOpacity(on ? 0.0F : 1.0F);
    return;
  }
  close->setVisible(true);
  inst.animations.animateSpring(
      close->opacity(), on ? 1.0F : 0.0F, Style::spring(on ? Tokens::springFade : Tokens::springFadeOut),
      [close, time](float progress) {
        close->setOpacity(progress);
        close->setVisible(progress > 0.001F);
        time->setOpacity(1.0F - progress);
      },
      {}, close
  );
  inst.surface->requestLayout();
}

void LiveActivityIsland::setBannerHover(Instance& inst, bool hover) {
  inst.pointerOver = hover;
  syncBannerHover(inst);
}

// Hovering the banner pauses its timeout; leaving restarts it with the resume time.
void LiveActivityIsland::syncBannerHover(Instance& inst) {
  // The keyboard on the banner holds it as a resting pointer does.
  inst.bannerHover =
      (inst.pointerOver || inst.shellKeyboard != LayerShellKeyboard::None) && inst.morph.shown() == Face::Banner;
  syncBannerClose(inst);
  syncBannerPause();
  syncOsdPause();
  syncActivityHold();
}

void LiveActivityIsland::syncActivityHold() {
  if (!m_activity.has_value() || !m_activity->held) {
    return;
  }
  m_activity->held(std::ranges::any_of(m_instances, [](const auto& i) {
    return !i->corner && (i->pointerOver || i->shellKeyboard != LayerShellKeyboard::None);
  }));
}

// The banner timer resumes with at least component.notification.resume_ms once neither the pointer nor a held reply keeps it.
void LiveActivityIsland::syncBannerPause() {
  const bool anyHover = std::ranges::any_of(m_instances, [](const auto& i) { return i->bannerHover; });
  const bool want = m_banner.has_value() && (anyHover || m_queue.held() == m_banner->id);
  if (m_bannerPausedFor.has_value() && (!want || m_bannerPausedFor->id != m_banner->id)) {
    const BannerPause paused = *m_bannerPausedFor;
    m_bannerPausedFor.reset();
    if (m_banner.has_value() && m_banner->id == paused.id && m_queue.bannerTimerRunning()) {
      // Long enough to read again after the pointer or reply releases it, never less than the notification had left.
      startBannerTimer(std::max(paused.left, std::chrono::milliseconds{Tokens::componentNotificationResumeMs}));
    }
  }
  if (want && !m_bannerPausedFor.has_value()) {
    const auto left = m_bannerTimer.active()
        ? std::chrono::ceil<std::chrono::milliseconds>(m_bannerDeadline - std::chrono::steady_clock::now())
        : std::chrono::milliseconds{m_banner->timeoutMs};
    m_bannerTimer.stop();
    m_bannerPausedFor = BannerPause{.id = m_banner->id, .left = left};
  }
}

void LiveActivityIsland::startReply(Instance& inst) {
  if (!m_banner.has_value() || inst.surface == nullptr) {
    return;
  }
  if (m_reply.phase == ReplyPhase::Typing && m_reply.id == m_banner->id && m_reply.inst == &inst) {
    return;
  }
  setReplyPhase(ReplyPhase::Typing, &inst);
}

void LiveActivityIsland::setReplyPhase(ReplyPhase phase, Instance* inst) {
  const auto live = [this](const Instance* i) {
    return i != nullptr && std::ranges::any_of(m_instances, [i](const auto& own) { return own.get() == i; });
  };
  const Reply was = m_reply;
  const bool fresh = phase != ReplyPhase::Off && m_banner.has_value()
                     && (was.phase == ReplyPhase::Off || was.id != m_banner->id || (inst != nullptr && inst != was.inst));
  if (phase == ReplyPhase::Off) {
    m_reply = {};
  } else if (fresh) {
    m_reply = Reply{.id = m_banner->id, .phase = phase, .inst = inst != nullptr ? inst : was.inst};
  } else {
    m_reply.phase = phase;
  }
  // Couldn't send keeps the keyboard: the field comes back with the draft without taking the keyboard again.
  const auto keepsKeyboard = [](ReplyPhase p) { return p == ReplyPhase::Typing || p == ReplyPhase::Failed; };
  if (live(was.inst) && keepsKeyboard(was.phase) && (!keepsKeyboard(m_reply.phase) || m_reply.inst != was.inst)) {
    was.inst->inputDispatcher.setFocus(nullptr);
    syncKeyboard(*was.inst);
  }
  if (m_reply.phase == ReplyPhase::Typing && live(m_reply.inst) && (fresh || was.phase != ReplyPhase::Typing)) {
    Instance& typing = *m_reply.inst;
    if (fresh) {
      clearNotificationReplyField(*typing.bannerReplyField);
      m_reply.focused = m_wayland != nullptr && m_wayland->lastKeyboardSurface() == typing.surface->wlSurface();
      // Exclusive only takes the keyboard; on demand once the surface has it (onKeyboardFocus), so a click elsewhere
      // or a covering OSD or activity never locks the keyboard on the island.
      m_reply.keyboard = m_reply.focused ? LayerShellKeyboard::OnDemand : LayerShellKeyboard::Exclusive;
      syncKeyboard(typing);
    }
    if (fresh || m_reply.focused) {
      typing.inputDispatcher.setFocus(typing.bannerReplyInput->inputArea());
    }
  }
  m_replyTimer.stop();
  if (m_reply.phase == ReplyPhase::Sent || m_reply.phase == ReplyPhase::Failed) {
    m_replyTimer.start(
        std::chrono::milliseconds{Tokens::componentNotificationSentMs},
        [this, alive = std::weak_ptr<bool>(m_alive)] {
          if (alive.expired()) {
            return;
          }
          if (m_reply.phase == ReplyPhase::Failed) {
            setReplyPhase(ReplyPhase::Typing);
            return;
          }
          const std::uint32_t id = m_reply.id;
          setReplyPhase(ReplyPhase::Off);
          apply(m_queue.dropIf([id](const BannerItem& b) { return b.id == id; }));
        }
    );
  }
  m_queue.setDraft(m_reply.phase != ReplyPhase::Off ? std::optional(m_reply.id) : std::nullopt);
  Queue::Step step = holdStep();
  step.changed = true;
  apply(step);
  // The reply went out: however Sent ends (its timer, a dropped banner, a removed island), the notification closes as
  // dismissed. Deferred, because the close drops the banner through apply().
  if (was.phase == ReplyPhase::Sent && m_reply.phase != ReplyPhase::Sent && m_notifications != nullptr) {
    DeferredCall::callLaterIfAlive(m_alive, [this, id = was.id] { (void)m_notifications->close(id, CloseReason::Dismissed); });
  }
}

LiveActivityIsland::Queue::Step LiveActivityIsland::holdStep() {
  const bool shown = m_banner.has_value() && m_banner->id == m_reply.id;
  if (m_reply.phase != ReplyPhase::Off && !shown) {
    return {};
  }
  const bool live = std::ranges::any_of(m_instances, [this](const auto& own) { return own.get() == m_reply.inst; });
  const bool typing = m_reply.phase == ReplyPhase::Typing && m_reply.focused && live;
  const bool hold = typing || m_reply.phase == ReplyPhase::Sent || m_reply.phase == ReplyPhase::Failed;
  if (hold == m_queue.held().has_value()) {
    return {};
  }
  return hold ? m_queue.hold() : m_queue.release();
}

// A click elsewhere takes the keyboard: the draft stays in the field, but the banner times out again unless the
// pointer or a click on the field keeps it.
void LiveActivityIsland::onKeyboardFocus(wl_surface* surface, bool entered) {
  const bool live = std::ranges::any_of(m_instances, [this](const auto& own) { return own.get() == m_reply.inst; });
  if (m_reply.phase == ReplyPhase::Off || !live || m_reply.inst->surface == nullptr || m_reply.inst->surface->wlSurface() != surface) {
    return;
  }
  m_reply.focused = entered;
  if (m_reply.behind) {
    return;
  }
  Instance& inst = *m_reply.inst;
  if (entered) {
    m_reply.keyboard = LayerShellKeyboard::OnDemand;
    syncKeyboard(inst);
  }
  inst.inputDispatcher.setFocus(entered && m_reply.phase == ReplyPhase::Typing ? inst.bannerReplyInput->inputArea() : nullptr);
  inst.surface->requestRedraw();
  apply(holdStep());
}

void LiveActivityIsland::sendReply(const std::string& text) {
  if (m_reply.phase != ReplyPhase::Typing || m_notifications == nullptr) {
    return;
  }
  const bool sent = m_notifications->invokeInlineReply(m_reply.id, text, false);
  if (sent && m_reply.inst != nullptr) {
    clearNotificationReplyField(*m_reply.inst->bannerReplyField);
  }
  if (!sent) {
    kLog.warn("notification #{}: inline reply not delivered", m_reply.id);
  }
  setReplyPhase(sent ? ReplyPhase::Sent : ReplyPhase::Failed);
}

void LiveActivityIsland::syncReply() {
  if (m_reply.phase == ReplyPhase::Off) {
    return;
  }
  const std::uint32_t id = m_reply.id;
  const bool island = std::ranges::any_of(m_instances, [this](const auto& own) { return own.get() == m_reply.inst; });
  const bool present = (m_banner.has_value() && m_banner->id == id)
                       || std::ranges::any_of(m_queue.queued(), [id](const BannerItem& b) { return b.id == id; });
  if (!island || !present) {
    setReplyPhase(ReplyPhase::Off);
    return;
  }
  const bool behind = m_banner.has_value() && m_banner->id != id;
  if (std::exchange(m_reply.behind, behind) == behind) {
    return;
  }
  Instance& inst = *m_reply.inst;
  const bool types = !behind && m_reply.focused && m_reply.phase == ReplyPhase::Typing;
  inst.inputDispatcher.setFocus(types ? inst.bannerReplyInput->inputArea() : nullptr);
  syncKeyboard(inst);
  if (!behind) {
    apply(holdStep());
  }
}

bool LiveActivityIsland::ownsKeyboardSurface(wl_surface* surface) const {
  return surface != nullptr && replyTakesKeys()
         && std::ranges::any_of(m_instances, [this](const auto& own) { return own.get() == m_reply.inst; })
         && m_reply.inst->surface != nullptr && m_reply.inst->surface->wlSurface() == surface;
}

void LiveActivityIsland::onKeyboardEvent(const KeyboardEvent& event) {
  // While an OSD or an activity covers the banner, or Couldn't send shows, keys go nowhere: no unseen text or send.
  const bool shown = m_queue.bannerShows() && m_banner->id == m_reply.id;
  if (m_reply.phase != ReplyPhase::Typing || m_reply.inst == nullptr || !shown) {
    return;
  }
  Instance& inst = *m_reply.inst;
  inst.inputDispatcher.keyEvent(event.sym, event.utf32, event.modifiers, event.pressed, event.preedit);
  inst.surface->requestRedraw();
}

LiveActivityIsland::KeyboardOwner LiveActivityIsland::keyboardOwner(const Instance& inst) const {
  if (m_reply.inst == &inst && replyTakesKeys()) {
    return KeyboardOwner::ReplyField;
  }
  return inst.shellKeyboard != LayerShellKeyboard::None ? KeyboardOwner::ShellFocus : KeyboardOwner::None;
}

void LiveActivityIsland::syncKeyboard(Instance& inst) {
  LayerShellKeyboard mode = LayerShellKeyboard::None;
  switch (keyboardOwner(inst)) {
  case KeyboardOwner::ReplyField:
    mode = m_reply.keyboard;
    break;
  case KeyboardOwner::ShellFocus:
    mode = inst.shellKeyboard;
    break;
  case KeyboardOwner::None:
    break;
  }
  inst.surface->setKeyboardInteractivity(mode);
}

void LiveActivityIsland::holdKeyboard(wl_surface* surface, LayerShellKeyboard mode) {
  for (auto& inst : m_instances) {
    if (inst->surface == nullptr || inst->surface->wlSurface() != surface) {
      continue;
    }
    inst->shellKeyboard = mode;
    syncKeyboard(*inst);
    syncBannerHover(*inst);
    inst->surface->requestRedraw();
    return;
  }
}

void LiveActivityIsland::rowsChanged() {
  if (m_rowsChanged) {
    m_rowsChanged();
  }
}

std::vector<ShellFocusSurfaces::Row> LiveActivityIsland::focusRows(wl_output* output) {
  std::vector<Row> rows;
  for (auto& inst : m_instances) {
    if (inst->output != output || inst->surface == nullptr || inst->sceneRoot == nullptr) {
      continue;
    }
    Row row{.surface = inst->surface->wlSurface(), .dispatcher = &inst->inputDispatcher, .index = 0, .items = {}};
    const auto add = [&row](const Button* button) { row.items.push_back(button->inputArea()); };
    if (inst->morph.shown() == Face::Banner && m_banner.has_value()) {
      const ReplyPhase reply =
          m_reply.inst == inst.get() && m_reply.id == m_banner->id ? m_reply.phase : ReplyPhase::Off;
      const std::size_t actions =
          reply == ReplyPhase::Sent ? 0 : std::min(m_banner->actions.size(), inst->bannerActions.size());
      for (std::size_t i = 0; i < actions; ++i) {
        // While a reply is typed the field stands where its button was, so the focus returns to that button.
        if (reply != ReplyPhase::Off && m_banner->actions[i].first == kInlineReplyKey) {
          row.items.push_back(inst->bannerReplyInput->inputArea());
        } else {
          add(inst->bannerActions[i]);
        }
      }
      add(inst->bannerClose); // hidden until the keyboard or the pointer holds the banner
    } else if (inst->morph.shown() == Face::Live && m_activity.has_value()) {
      row.index = 1;
      if (m_activity->textAction.has_value()) {
        add(inst->textAction);
      }
      if (!m_activity->thirdGlyph.empty()) {
        add(inst->third);
      }
      if (!m_activity->secondaryGlyph.empty()) {
        add(inst->secondary);
      }
      if (!m_activity->actionGlyph.empty()) {
        add(inst->action);
      }
      if (m_activity->transport.has_value()) {
        for (const Button* button : {inst->speed, inst->back, inst->pause, inst->forward}) {
          add(button);
        }
      }
    }
    if (!row.items.empty()) {
      rows.push_back(std::move(row));
    }
  }
  return rows;
}

// The close button closes the notification (it leaves the notification center); the banner Returns into the island.
void LiveActivityIsland::closeBanner() {
  if (!m_banner.has_value()) {
    return;
  }
  const std::uint32_t id = takeBanner();
  if (m_notifications != nullptr) {
    (void)m_notifications->close(id, CloseReason::Dismissed);
  }
}

void LiveActivityIsland::startBannerSpring(Instance& inst, bool dismiss, float speed) {
  // The card keeps one row or column on the output: a surface with nothing visible gets no frame callbacks, and its
  // client would never draw again.
  const float target = dismiss ? bannerLimit(inst) : 0.0F;
  const bool horizontal = inst.dragAxis == BannerSwipeAxis::Horizontal;
  const bool reduced = MotionService::instance().reduced();
  // A sideways release settles on page with the finger's velocity; reduced motion settles on close without it.
  const Tokens::Spring& token = horizontal ? (reduced ? Tokens::springClose : Tokens::springPage)
      : dismiss                             ? Tokens::springCollapse
                                            : Tokens::springMorph;
  const float velocity = horizontal && reduced ? 0.0F : speed;
  inst.dragDismiss = dismiss;
  inst.dragSpring.emplace(inst.dragOffset, target, Style::spring(token), velocity);
  inst.dragSpring->setThreshold(desk::motion::kSpringEndPx);
  inst.surface->requestFrameTick();
}

// The whole surface moves, so the card keeps its size, glass and text on the way. Coming in starts out of sight, or
// where the card is when it was still leaving.
void LiveActivityIsland::slideBanner(Instance& inst, bool in) {
  const bool turns = inst.slide != Instance::Slide::None || inst.dragSpring.has_value();
  const double speed = inst.dragSpring ? inst.dragSpring->velocity() : 0.0;
  inst.dragging = false;
  inst.scrollEnd.stop();
  if (in && inst.morph.shown() == Face::Rest) {
    inst.animations.cancel(inst.morph.apply(Morph::Snap{Face::Banner}).cancel);
    inst.reveal = 1.0F;
    inst.from = inst.to = inst.cur = faceRect(inst, Face::Banner);
    inst.cornerStart = true;
    inst.dskTarget.reset();
  }
  if (inst.dragAxis != BannerSwipeAxis::Horizontal) {
    if (inst.dragOffset != 0.0F) {
      applyBannerOffset(inst, 0.0F);
    }
    inst.dragAxis = BannerSwipeAxis::Horizontal;
  }
  if (in && !turns) {
    applyBannerOffset(inst, bannerLimit(inst));
  }
  if (in && inst.cornerStart) {
    syncDsk(inst, false, false);
    applyReveal(inst, 1.0F);
  }
  inst.slide = in ? Instance::Slide::In : Instance::Slide::Out;
  inst.dragDismiss = false;
  springSlide(inst, speed);
  inst.slideStarts = !turns;
}

void LiveActivityIsland::springSlide(Instance& inst, double speed) {
  const bool in = inst.slide == Instance::Slide::In;
  inst.dragSpring.emplace(
      inst.dragOffset, in ? 0.0F : bannerLimit(inst), Style::spring(in ? Tokens::springPage : Tokens::springClose), speed
  );
  inst.dragSpring->setThreshold(desk::motion::kSpringEndPx);
  inst.surface->requestFrameTick();
}

void LiveActivityIsland::finishSlide(Instance& inst) {
  if (std::exchange(inst.slide, Instance::Slide::None) == Instance::Slide::Out) {
    snapToRest(inst);
    inst.bannerSwap.forget();
  }
  applyBannerOffset(inst, 0.0F);
  finishReveal(inst);
}

void LiveActivityIsland::stepBannerSpring(Instance& inst, float deltaMs) {
  if (!inst.dragSpring) {
    return;
  }
  if (inst.dsk == nullptr) {
    inst.dragSpring.reset();
    inst.slide = Instance::Slide::None;
    return;
  }
  if (inst.dragDismiss && bannerDragStale(inst)) {
    inst.dragDismiss = false;
    inst.dragSpring.emplace(inst.dragSpring->value(), 0.0, Style::spring(Tokens::springMorph), inst.dragSpring->velocity());
    inst.dragSpring->setThreshold(desk::motion::kSpringEndPx);
  }
  if (std::exchange(inst.slideStarts, false)) {
    deltaMs = 0.0F;
  }
  applyBannerOffset(
      inst, static_cast<float>(inst.dragSpring->step(deltaMs * MotionService::instance().speed() / 1000.0))
  );
  const bool gone = (inst.dragDismiss || inst.slide == Instance::Slide::Out)
      && std::abs(inst.dragOffset) >= std::abs(bannerLimit(inst)) - 1.0F;
  if (!gone && !inst.dragSpring->settled()) {
    inst.surface->requestFrameTick();
    return;
  }
  inst.dragSpring.reset();
  if (inst.slide != Instance::Slide::None) {
    finishSlide(inst);
    return;
  }
  finishBannerDrag(inst, inst.dragDismiss);
}

void LiveActivityIsland::finishBannerDrag(Instance& inst, bool dismiss) {
  auto* instPtr = &inst;
  if (dismiss && m_banner.has_value() && m_banner->card == inst.dragBannerId) {
    // Off the output nothing has to fade: a banner that comes next must not bring the swiped one's text back.
    inst.bannerSwap.forget();
    if (inst.space.end) {
      // The next one opens in the corner as every banner does.
      inst.cornerRest = true;
      snapToRest(inst);
      applyBannerOffset(inst, 0.0F);
      endBanner();
      return;
    }
    endBanner();
    // The card is off the output: settle the new face at once, then bring the surface back.
    MorphHost host{*this, *instPtr};
    instPtr->morph.jump(host);
    instPtr->reveal = 1.0F;
    instPtr->from = instPtr->to;
    instPtr->dskTarget.reset();
    syncDsk(*instPtr, false, false);
    applyReveal(*instPtr, 1.0F);
    if (instPtr->dsk != nullptr && !MotionService::instance().reduced()) {
      // The new face comes down from the output's top edge.
      const Rect face = faceRect(*instPtr, instPtr->morph.shown());
      const float hidden = -(face.y + face.h - 1.0F) * instPtr->scale;
      instPtr->dragAxis = BannerSwipeAxis::Vertical;
      instPtr->dragDismiss = false;
      applyBannerOffset(*instPtr, hidden);
      instPtr->dragSpring.emplace(hidden, 0.0, Style::spring(Tokens::springMorph), 0.0);
      instPtr->surface->requestFrameTick();
      return;
    }
  }
  if (instPtr->dsk != nullptr) {
    applyBannerOffset(*instPtr, 0.0F);
  }
}

std::vector<wl_surface*> LiveActivityIsland::surfaces() const {
  std::vector<wl_surface*> out;
  for (const auto& inst : m_instances) {
    if (inst != nullptr && inst->surface != nullptr && inst->surface->wlSurface() != nullptr) {
      out.push_back(inst->surface->wlSurface());
    }
  }
  return out;
}

std::string LiveActivityIsland::describeActivity() const {
  if (!m_activity.has_value()) {
    return "none";
  }
  // Fields are joined by "|"; a "|" inside a field is written "\\|" and a line break becomes a space.
  const auto field = [](std::string text) {
    std::string out;
    for (const char c : text) {
      if (c == '|') {
        out += "\\|";
      } else {
        out += (c == '\n' || c == '\r') ? ' ' : c;
      }
    }
    return out;
  };
  // A button with words stands where a primary glyph would.
  return field(m_activity->title) + "|" + field(m_activity->subtitle) + "|" + field(m_activity->secondaryGlyph) + "|"
      + field(m_activity->textAction.has_value() ? m_activity->textAction->label : m_activity->actionGlyph)
      + (m_activity->thirdGlyph.empty() ? "" : "|" + field(m_activity->thirdGlyph));
}

bool LiveActivityIsland::pressActivityButton(std::string_view button) {
  if (!m_activity.has_value()) {
    return false;
  }
  const auto& action = button == "third"       ? m_activity->thirdAction
      : button == "secondary"              ? m_activity->secondaryAction
      : m_activity->textAction.has_value() ? m_activity->textAction->run
                                           : m_activity->action;
  if (!action) {
    return false;
  }
  action();
  return true;
}

void LiveActivityIsland::syncBars() {
  const MprisService* mpris = m_mpris ? m_mpris() : nullptr;
  const auto player = mpris != nullptr ? mpris->activePlayer() : std::nullopt;
  m_barsPlaying = player.has_value() && player->playbackStatus == PlaybackStatus::Playing
      && std::ranges::any_of(m_instances, [](const auto& inst) { return !restHidden(*inst); });
  PipeWireSpectrum* spectrum = m_spectrum ? m_spectrum() : nullptr;
  if (!m_barsPlaying) {
    if (spectrum != nullptr && m_spectrumListener != 0) {
      spectrum->removeChangeListener(m_spectrumListener);
    }
    m_spectrumListener = 0;
    return;
  }
  if (spectrum != nullptr && m_spectrumListener == 0) {
    // Real bars draw at the spectrum's rate: one frame tick per change, none while the bands stay put.
    m_spectrumListener = spectrum->addChangeListener(static_cast<int>(std::tuple_size_v<decltype(Instance::barBox)>), [this] {
      requestBarTicks();
    });
  }
  requestBarTicks();
}

void LiveActivityIsland::requestBarTicks() {
  const bool real = realSpectrum();
  for (auto& inst : m_instances) {
    if (barsDrawn(*inst, real)) {
      inst->surface->requestFrameTick();
    }
  }
}

void LiveActivityIsland::syncHoverProgress(Instance& inst) {
  const MprisService* mpris = m_mpris ? m_mpris() : nullptr;
  const auto player = mpris != nullptr ? mpris->activePlayer() : std::nullopt;
  const auto position = mpris != nullptr ? mpris->positionActive() : std::nullopt;
  const bool known = player.has_value() && player->lengthUs > 0 && position.has_value();
  inst.hoverProgress->setProgress(known ? std::clamp(static_cast<float>(*position) / static_cast<float>(player->lengthUs), 0.0F, 1.0F) : 0.0F);
  if (!known || player->playbackStatus != PlaybackStatus::Playing || inst.morph.shown() != Face::HoverMedia) {
    inst.hoverTick.stop();
    return;
  }
  // One wakeup per pixel of travel re-reads the projected position.
  const float width = std::max(1.0F, inst.hoverProgress->width());
  const auto interval = std::chrono::milliseconds(
      static_cast<std::int64_t>(std::clamp(static_cast<float>(player->lengthUs / 1000) / width, 250.0F, 1000.0F))
  );
  inst.hoverTick.start(interval, [this, instPtr = &inst] {
    syncHoverProgress(*instPtr);
    instPtr->surface->requestRedraw();
  });
}

void LiveActivityIsland::stepBars(Instance& inst, float deltaMs) {
  const bool real = realSpectrum();
  if (!m_barsPlaying || !barsDrawn(inst, real)) {
    return;
  }
  inst.barsPhase += deltaMs / 1000.0F;
  bool settled = true;
  if (inst.bars != nullptr) {
    PipeWireSpectrum* spectrum = m_spectrum ? m_spectrum() : nullptr;
    // Each bar closes 40 % of its gap every 33 ms, whatever the tick rate.
    const float follow = 1.0F - std::pow(0.6F, deltaMs / 33.0F);
    const float phase = inst.barsPhase;
    for (std::size_t i = 0; i < inst.barBox.size(); ++i) {
      const auto n = static_cast<float>(i);
      float target = 0.0F;
      if (real) {
        const auto& values = spectrum->values(m_spectrumListener);
        target = i < values.size() ? std::clamp(values[i], 0.0F, 1.0F) : 0.0F;
      } else {
        // No audio source: a smooth pseudo-random level that moves only while playing.
        target = 0.5F + 0.5F * std::sin(phase * (5.1F + n * 1.7F) + n * 2.1F) * (0.65F + 0.35F * std::sin(phase * 2.3F + n));
      }
      target = std::clamp(target, 0.0F, 1.0F);
      inst.barLevel[i] += (target - inst.barLevel[i]) * follow;
      settled = settled && std::abs(target - inst.barLevel[i]) < 0.005F;
      const float barsH = barsHeight(inst);
      const float h = 4.0F + inst.barLevel[i] * (barsH - 4.0F);
      // Paint-only resize: a layout pass here would rebuild the whole island content every tick.
      inst.barBox[i]->setFrameSize(kBarWidth, h);
      inst.barBox[i]->setPosition(n * (kBarWidth + kBarGap), std::round((barsH - h) * 0.5F));
    }
  }
  if (inst.morph.shown() == Face::Rest && inst.mediaGroup != nullptr && inst.mediaGroup->visible() && !restHidden(inst)) {
    inst.surface->requestRedraw();
  }
  if (barsLoop(inst, real) || !settled) {
    inst.surface->requestFrameTick();
  }
}

bool LiveActivityIsland::realSpectrum() const {
  PipeWireSpectrum* spectrum = m_spectrum ? m_spectrum() : nullptr;
  return spectrum != nullptr && m_spectrumListener != 0 && !spectrum->idle();
}

// The client draws this instance's bars: Rest is on screen, or still leaving it, without compositor bar shapes.
bool LiveActivityIsland::barsDrawn(const Instance& inst, bool real) const {
  return (inst.morph.shown() == Face::Rest || !inst.morph.settled()) && inst.mediaGroup != nullptr && inst.mediaGroup->visible()
      && (real || !inst.barShapeKey) && !restUnderFullscreen(inst) && !restHidden(inst);
}

// Fake levels move without new data, so the instance asks for every frame tick.
bool LiveActivityIsland::barsLoop(const Instance& inst, bool real) const { return barsDrawn(inst, real) && !real; }

void LiveActivityIsland::syncBarShapes(Instance& inst) {
  std::optional<std::array<float, 6>> key;
  // During a rest change the client draws the bars, which move with their part.
  if (inst.dsk != nullptr && inst.dsk->hasShapes() && inst.bars != nullptr && inst.morph.shown() == Face::Rest && inst.morph.settled()
      && inst.restChangeId == 0 && inst.mediaGroup->visible() && !realSpectrum() && !restUnderFullscreen(inst) && !restHidden(inst)
      && MotionService::instance().enabled() && !MotionService::instance().reduced()) {
    float x = 0.0F;
    float y = 0.0F;
    Node::absolutePosition(inst.bars, x, y);
    const Color c = colorForRole(ColorRole::Accent, 1.0F, inst.bars);
    key = std::array<float, 6>{x, y, c.r, c.g, c.b, c.a};
  }
  if (key == inst.barShapeKey) {
    return;
  }
  if (key) {
    const double k = inst.scale;
    for (std::size_t i = 0; i < inst.barShape.size() && key; ++i) {
      if (inst.barShape[i] == nullptr) {
        inst.barShape[i] = std::make_unique<DskShapeClient>(*inst.dsk);
      }
      DskShapeClient& shape = *inst.barShape[i];
      // The key is in surface px: absolutePosition includes the scene root's scale.
      const double x = (*key)[0] + static_cast<float>(i) * (kBarWidth + kBarGap) * k;
      const double y = (*key)[1];
      shape.set(DskShapeClient::Property::Fill, {(*key)[2], (*key)[3], (*key)[4], (*key)[5]});
      shape.set(DskShapeClient::Property::Radius, {1.5 * k, 0.0, 0.0, 0.0});
      const double barsH = barsHeight(inst);
      shape.set(DskShapeClient::Property::Clip, {x, y + (barsH - 4.0) * 0.5 * k, kBarWidth * k, 4.0 * k});
      if (!shape.loop(DskShapeClient::Property::Clip, DskShapeClient::Wave::Noise, 1100, static_cast<std::uint32_t>(i + 1),
                      {x, y, kBarWidth * k, barsH * k})) {
        kLog.debug("media bars: the compositor cannot loop");
        key.reset();
      }
    }
  }
  if (!key) {
    for (auto& shape : inst.barShape) {
      shape.reset();
    }
  }
  const Rect restR = faceRect(inst, Face::Rest);
  kLog.debug(
      "media bars: {} at ({:.1f}, {:.1f}) scale {:.2f}, rest pill ({:.1f}, {:.1f} {:.1f}x{:.1f}) (face {}, morph {}, driver {}, "
      "media {}, real spectrum {})",
      key ? "compositor loop" : "client", key ? (*key)[0] : 0.0F, key ? (*key)[1] : 0.0F, inst.scale, restR.x, restR.y,
      restR.w, restR.h, static_cast<int>(inst.morph.shown()), static_cast<int>(inst.morph.phase()), inst.morph.driver(), inst.mediaGroup->visible(),
      realSpectrum()
  );
  inst.barShapeKey = key;
  for (Box* box : inst.barBox) {
    box->setVisible(!key);
  }
}

void LiveActivityIsland::openQuietMenu(Instance& inst, float x, float y) {
  if (inst.morph.shown() != Face::Banner || !drawsBanner(inst) || m_notifications == nullptr) {
    return; // no banner, or another one is taking the card
  }
  if (m_quietMenu == nullptr) {
    m_quietMenu = std::make_unique<ContextMenuPopup>(*m_wayland, *m_renderContext);
  }
  m_quietMenu->setShadowConfig(shadowSettings(m_config->config()));
  m_quietMenu->setOnActivate([this, app = m_banner->app](const ContextMenuControlEntry& entry) {
    if (entry.id < 0) {
      return;
    }
    if (!quiet_menu::apply(*m_notifications, app, entry.id)) {
      PanelManager::instance().openSettingsWindow("notifications", true);
    } else if (m_notifications->appMute(app.app) != nullptr) {
      // Its banners go now; the notification center keeps the notifications.
      apply(m_queue.dropIf([&app](const BannerItem& b) { return b.rank != BannerRank::Urgent && b.app.app == app.app; }));
    }
  });
  m_quietMenu->open(ContextMenuPopupRequest{
      .entries = quiet_menu::entries(*m_notifications, m_banner->app),
      .minMenuWidth = Tokens::componentMenuFixedWidth * inst.scale,
      .contentScale = inst.scale,
      .anchor = ContextMenuPopup::pointerAnchor(static_cast<std::int32_t>(x), static_cast<std::int32_t>(y)),
      .parent = PopupParent{.surface = inst.surface.get(), .output = m_wayland->outputId(inst.output)},
      .pointerParentSurface = inst.surface.get(),
      .placement = ContextMenuPopup::pointerPlacement(),
  });
}

bool LiveActivityIsland::onPointerEvent(const PointerEvent& event) {
  if (m_quietMenu != nullptr && m_quietMenu->isOpen() && m_quietMenu->onPointerEvent(event)) {
    return true;
  }
  bool consumed = false;
  for (auto& inst : m_instances) {
    if (inst->surface == nullptr || inst->sceneRoot == nullptr) {
      continue;
    }
    // Surface px: the scene root's scale maps them to layout px.
    const auto x = static_cast<float>(event.sx);
    const auto y = static_cast<float>(event.sy);
    const bool ours = event.surface == inst->surface.get();
    switch (event.type) {
    case PointerEvent::Type::Enter:
      if (ours) {
        inst->pointerInside = true;
        tellPointer(*inst, shell::BarPointer::Enter, x, y);
        inst->inputDispatcher.pointerEnter(x, y, event.serial);
      }
      break;
    case PointerEvent::Type::Leave:
      if (ours) {
        inst->pointerInside = false;
        tellPointer(*inst, shell::BarPointer::Leave, x, y);
        inst->inputDispatcher.pointerLeave();
      }
      break;
    case PointerEvent::Type::Motion:
      if (inst->pointerInside) {
        tellPointer(*inst, shell::BarPointer::Move, x, y);
        inst->inputDispatcher.pointerMotion(x, y, 0);
      }
      break;
    case PointerEvent::Type::Button:
      if (inst->pointerInside) {
        if (event.pressed) {
          tellPointer(*inst, shell::BarPointer::Press, x, y);
        }
        inst->inputDispatcher.pointerMotion(x, y, event.serial);
        inst->inputDispatcher.pointerButton(x, y, event.button, event.pressed, event.serial, event.time, event.touch);
        consumed = true;
      }
      break;
    case PointerEvent::Type::Axis:
      if (inst->pointerInside) {
        inst->axisInverted = event.axisInverted;
        consumed = inst->inputDispatcher.pointerAxis(
                       x, y, event.axis, event.axisSource, event.axisValue, event.axisDiscrete, event.axisValue120,
                       event.axisLines, event.axisGestureSerial
                   )
            || consumed;
      }
      break;
    }
    if (inst->sceneRoot->paintDirty() || inst->sceneRoot->layoutDirty()) {
      inst->surface->requestRedraw();
    }
  }
  return consumed;
}

void LiveActivityIsland::syncVisibility() {
  std::unordered_set<wl_output*> now;
  for (const auto& inst : m_instances) {
    now.insert(inst->output);
  }
  const auto before = std::exchange(m_visibleOutputs, now);
  if (!m_visibilityCallback) {
    return;
  }
  for (wl_output* output : now) {
    if (!before.contains(output)) {
      m_visibilityCallback(output, true);
    }
  }
  for (wl_output* output : before) {
    if (!now.contains(output)) {
      m_visibilityCallback(output, false);
    }
  }
}
