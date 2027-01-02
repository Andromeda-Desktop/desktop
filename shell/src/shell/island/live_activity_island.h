#pragma once

#include "core/signal.h"
#include "core/timer_manager.h"
#include "render/animation/animation_manager.h"
#include "render/scene/input_dispatcher.h"
#include "motion/desk_motion.h"
#include "notification/notification.h"
#include "bar/center_island_space.h"
#include "shell/chrome_edges.h"
#include "shell/chrome_leaving.h"
#include "shell/focus/shell_focus.h"
#include "shell/island/banner_corner.h"
#include "shell/island/island_banner_swap.h"
#include "shell/island/island_banner_swipe.h"
#include "shell/island/island_morph_driver.h"
#include "shell/island/island_privacy_rows.h"
#include "notification/app_mutes.h"
#include "shell/island/island_queue.h"
#include "shell/live_activity.h"
#include "system/icon_resolver.h"
#include "shell/osd/osd_overlay.h"
#include "wayland/glass_surface.h"
#include "wayland/layer_surface.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

class ContextMenuPopup;
class Box;
class Button;
class CalendarService;
class ClipboardService;
class HttpClient;
class Image;
struct Notification;
enum class NotificationEvent;
class PipeWireSpectrum;
class DskSurfaceClient;
class DskShapeClient;
class ConfigService;
class Flex;
class Glyph;
class InputArea;
class NotificationManager;
class MprisService;
class PipeWireService;
class Input;
class Label;
class Node;
class ProgressBar;
class RenderContext;
class WaylandConnection;
struct KeyboardEvent;
struct PointerEvent;
struct wl_output;
struct wl_surface;

// The center island of the top or bottom islands bar. At rest it is a pill in the bar row with the clock and the privacy
// dots. A live activity grows it away from the bar edge, over windows, with a shadow and tint. An arriving notification
// (a banner) shows in the trailing corner on the bar's side instead, on a surface of its own (Instance::corner), so it
// covers neither the clock nor what opens under it. With a full-width bar the island itself is in that corner.
class LiveActivityIsland : public ShellFocusSurfaces {
public:
  using VisibilityCallback = std::function<void(wl_output*, bool)>;
  using SpaceProvider = std::function<std::optional<CenterIslandSpace>(wl_output*)>;

  LiveActivityIsland();
  ~LiveActivityIsland();

  LiveActivityIsland(const LiveActivityIsland&) = delete;
  LiveActivityIsland& operator=(const LiveActivityIsland&) = delete;

  void initialize(WaylandConnection& wayland, ConfigService* config, RenderContext* renderContext);
  // Runs per output with true when its island shows and false when it is gone, so the bar can hide that center section.
  void setVisibilityCallback(VisibilityCallback callback);
  void setSpaceProvider(SpaceProvider provider);
  // The corner of an output where its banners show (nullopt: the island is there itself), and what else stands in that
  // corner now. A banner takes its place as it opens and keeps it until it is gone.
  using TakenProvider = std::function<std::vector<banner_corner::Taken>(wl_output*)>;
  void setBannerCorner(SpaceProvider space, TakenProvider taken);
  // How far up from the output's lower edge a card in its lower trailing corner reaches at its tallest; 0 without one,
  // and for a card that opened past the one that asks.
  [[nodiscard]] float cornerReach(const wl_output* output) const;
  // The clock's width in a row, at rest and as this frame draws it: the pills beside it glide along.
  void setClockWidthCallback(std::function<void(wl_output*, float rest, float drawn)> callback) {
    m_clockWidth = std::move(callback);
  }
  // The pointer on the clock at rest in a bar. On a card that opened out of it, it comes as a press: the dock beside the
  // bar would stand under the card.
  void setPointerCallback(std::function<void(const shell::PointerOnBar&)> callback) { m_pointer = std::move(callback); }
  // Runs when the island of an output opens over the bar row beside it, and when it is back at rest.
  void setCoverCallback(std::function<void(wl_output*, bool covered)> callback) { m_cover = std::move(callback); }
  // True while a look change is moving the bars on this output: an island surface created or dropped then fades
  // and scales instead of appearing or vanishing. Unset, every island surface appears and vanishes at once.
  using TransitionPredicate = std::function<bool(wl_output*)>;
  void setTransitionPredicate(TransitionPredicate predicate) { m_transitionPredicate = std::move(predicate); }
  // The island card a sheet grows out of: its surface, its x, y, width, height there, its centre and its rect on the output.
  struct SheetSource {
    wl_surface* surface = nullptr;
    std::array<float, 4> rect{};
    float anchorX = 0.0F;
    float anchorY = 0.0F;
    std::array<float, 4> outputRect{};
  };
  using OpenCallback = std::function<void(wl_output*, std::string_view, std::optional<SheetSource>)>;
  // Brings the media player of the bus forward; the island media tap and its hover card call it.
  void setOpenPlayer(std::function<void(const std::string& busName, const std::string& desktopEntry)> openPlayer) {
    m_openPlayer = std::move(openPlayer);
  }
  // Opens what a banner without a default action came from (notification_sender::open).
  void setOpenSender(std::function<void(const std::string& desktopEntry, const std::string& name)> openSender) {
    m_openSender = std::move(openSender);
  }
  // False while hover cards must stay closed: a sheet is open beside the island.
  void setHoverGate(std::function<bool()> gate) { m_hoverGate = std::move(gate); }
  // Sources of the rest content, and the click on the rest pill.
  void setRestSources(
      std::function<PipeWireService*()> pipewire, std::function<MprisService*()> mpris, NotificationManager* notifications,
      OpenCallback open
  );
  // What the privacy card can name and end: phones in Link remote control, and the shell's own screen recorder.
  struct PrivacyActions {
    std::function<std::vector<island_privacy::Viewer>()> remoteViewers;
    std::function<void(const std::string& deviceId)> stopRemote;
    std::function<bool()> recording;
    std::function<void()> stopRecording;
  };
  void setPrivacyActions(PrivacyActions actions) { m_privacyActions = std::move(actions); }
  // Album art download, audio levels for the media bars, and the next event of the idle hover face.
  void setExtraSources(HttpClient* http, std::function<PipeWireSpectrum*()> spectrum, CalendarService* calendar);
  // Date text at rest changes at midnight; the hover clock changes every minute.
  void onTimeTick();
  // Returns whether the island takes the OSD.
  [[nodiscard]] bool showOsd(const OsdContent& content);
  [[nodiscard]] bool osdVisible() const;
  // Returns whether the island takes the banner.
  [[nodiscard]] bool showBanner(const Notification& notification, NotificationEvent event);
  // Where a banner's Copy code action puts a one-time code it found in the notification; none: no Copy action.
  void setClipboard(ClipboardService* clipboard) { m_clipboard = clipboard; }
  // Do Not Disturb turned on: drops the banners that respect it.
  void hideDndSuppressed();
  // Drops the banner and the queued banners; they stay in the notification history.
  void clearBanners();
  // A panel opened, closed or moved: a banner it would lie on waits, with its whole time, until the panel closes.
  void syncOpenCard();
  // A banner shows, or waits under a card.
  [[nodiscard]] bool showsBanner() const noexcept { return m_banner.has_value(); }
  void setActivity(std::optional<LiveActivity> activity);
  // New loudness for the activity that shows a level: moves its bars without another layout.
  void setLevels(const std::array<float, 6>& levels);
  // Outputs that show a fullscreen window. There the island rests under the window and shows only a ringing call
  // (LiveActivity::overFullscreen), a critical banner or an accessibility OSD; banners and OSDs that no output can show
  // are dropped.
  void setFullscreenOutputs(std::vector<wl_output*> outputs);
  // The lock screen editor is open: every face goes under it, so a banner never covers the editor's top bar.
  void setUnderEditor(bool underEditor);
  // IPC: "none" or "title|subtitle|secondary glyph|primary glyph"; press runs the button's action.
  [[nodiscard]] std::string describeActivity() const;
  // Panels keep these in their focus grab, so a tap on the island toggles its sheet instead of dismissing it first.
  [[nodiscard]] std::vector<wl_surface*> surfaces() const;
  [[nodiscard]] std::string clockText() const;
  [[nodiscard]] std::string clockTime() const; // the time of day in the user's 12/24 h format
  // The clock calendar shows Bikram Sambat (control_center.calendar.nepali_calendar): the dates follow it.
  [[nodiscard]] bool nepaliCalendar() const;
  bool pressActivityButton(std::string_view button); // primary, secondary or third
  // The bar layout, the config, or the privacy state changed.
  void refresh();
  // A callable that refreshes while this island lives and does nothing after.
  [[nodiscard]] std::function<void()> refresher();
  void onOutputChange();
  bool onPointerEvent(const PointerEvent& event);
  // The banner's reply field takes the keys while the island surface has the keyboard focus.
  [[nodiscard]] bool ownsKeyboardSurface(wl_surface* surface) const;
  void onKeyboardEvent(const KeyboardEvent& event);
  // Keyboard reach: the shown banner's buttons are one row, the shown activity's another.
  [[nodiscard]] std::vector<Row> focusRows(wl_output* output) override;
  void holdKeyboard(wl_surface* surface, LayerShellKeyboard mode) override;
  void setRowsChangedCallback(std::function<void()> callback) { m_rowsChanged = std::move(callback); }

private:
  struct Rect {
    float x = 0.0F;
    float y = 0.0F;
    float w = 0.0F;
    float h = 0.0F;
    float radius = 0.0F;
  };

  enum class Face : std::uint8_t { Rest, HoverMedia, HoverIdle, Osd, Banner, Live, Privacy };
  static constexpr std::size_t kFaceCount = 7;
  using MorphDriver = IslandMorphDriver<Face, Rect, AnimationManager::Id>;
  using Morph = MorphDriver::Morph;

  // A rest-content part that a rest change (P7a) moves, fades in or lets go; places are scene px before the root scale.
  struct RestPart {
    Node* node = nullptr;
    bool shown = false;   // in the target state
    bool leaving = false; // shown before the change: drawn at its old place, out of the layout, until the change ends
    float fromX = 0.0F;   // drawn place, opacity and scale when the change began
    float fromY = 0.0F;
    float fromOpacity = 0.0F;
    float fromScale = 1.0F;
  };
  static constexpr std::size_t kRestParts = 10;

  struct Instance {
    wl_output* output = nullptr;
    bool corner = false;       // shows only the banners, in the trailing corner
    bool bannersApart = false; // an island beside such a surface: it shows no banner
    // The way of a card in the corner past what stood there as it opened (banner_corner::clearOf), logical px.
    std::int32_t cornerLift = 0;
    std::int32_t cornerShift = 0;
    bool cornerSecond = false; // it opened past a card that comes and goes (banner_corner::Taken::passing)
    // A banner that opens from nothing in the corner, or closes there, grows from and shrinks to 0.92 of its own size.
    bool cornerRest = false;
    bool cornerStart = false; // it opens, and its first frame has not been drawn: its size can still change
    // Theme, palette and glass-slider changes re-apply the material, as on the bar and dock.
    Signal<>::ScopedConnection paletteConn;
    Signal<>::ScopedConnection glassConn;
    float width = 0.0F; // surface width: the widest card
    CenterIslandSpace space;
    float outputWidth = 0.0F; // logical
    float liveWidth = 0.0F; // widest card the free center space allows
    // Last blur and input regions sent; nullopt = none yet. A tick with the same rects sends nothing.
    std::optional<std::vector<InputRect>> sentBlur;
    std::optional<std::vector<InputRect>> sentInput;
    // Last content region sent (surface px); nullopt = none yet.
    std::optional<std::vector<InputRect>> sentContent;
    float restWidth = 0.0F;
    std::optional<bool> covered; // its card lies over the pills beside it; nullopt = the bar has not been told yet
    float restLead = 0.0F; // rest pill: gap before the content's leading edge
    float restLength = 0.0F; // lane pill height, hugging its stacked content
    float restPadTop = 0.0F; // lane pill: rows above the stacked content
    float scale = 1.0F; // surface px per layout px
    float cornerScale = 1.0F; // corner_radius_scale the scene was built with
    std::unique_ptr<LayerSurface> surface;
    // Our compositor morphs the island (clip and radius) and draws its shadow; null on other compositors.
    DskSurfaceClient* dsk = nullptr; // surface's own
    // On our compositor the island glass is shapes and the surface clip spans the surface: in a bar lane the pill and
    // the card are two shapes, so the pill stays beside its card; in a row one card shape morphs between the faces
    // (rowGlass). Null elsewhere. After `dsk`, so destroyed first.
    std::unique_ptr<DskShapeClient> pillShape;
    std::unique_ptr<DskShapeClient> cardShape;
    std::optional<DskSurfaceClient::Value> pillClip; // last clip sent to pillShape; nullopt = none yet
    bool cardWanted = false; // the shown face has a card beside the pill
    bool cardOpen = false;                           // cardShape has a clip, so it draws glass
    // The cards of the waiting banners, nearest first; created before cardShape, so they draw under it.
    struct PeekGlass {
      std::unique_ptr<DskShapeClient> shape;
      std::optional<DskSurfaceClient::Value> clip; // last target sent; nullopt = it draws no glass
      bool out = false;
    };
    std::array<PeekGlass, 2> peekGlass;
    // Rest-face waveform drawn by the compositor as flat looping shapes; after `dsk`, so destroyed first.
    std::array<std::unique_ptr<DskShapeClient>, 3> barShape;
    std::optional<std::array<float, 6>> barShapeKey; // x, y, r, g, b, a of the looping bars; empty = client bars
    // sceneRoot must be destroyed before `animations`: ~Node() cancels its animations.
    AnimationManager animations;
    std::unique_ptr<Node> sceneRoot;
    InputDispatcher inputDispatcher; // after sceneRoot: it points into the scene
    bool pointerInside = false;
    Box* shadow = nullptr; // glass drop shadow of the rest pill
    float pad = 0.0F;      // surface rows above the island, for the shadow bleed
    Box* material = nullptr;
    Box* tint = nullptr;
    Box* ring = nullptr;
    InputArea* restArea = nullptr;
    std::array<Node*, kFaceCount> faceNode{};
    std::array<float, kFaceCount> faceWidth{};
    std::array<float, kFaceCount> faceHeight{};
    Box* micDot = nullptr;
    Box* cameraDot = nullptr;
    Box* screenDot = nullptr;
    Node* mediaGroup = nullptr;
    Label* mediaTitle = nullptr;
    Node* artPlaceholder = nullptr;
    Image* art = nullptr;
    Node* bars = nullptr;
    std::array<Box*, 3> barBox{};
    std::array<float, 3> barLevel{};
    float barsPhase = 0.0F; // seconds of fake-bar motion
    Label* date = nullptr;    // in a row "Sat 12 Dec" before the time; in the lane the day number or the elapsed time
    Label* time = nullptr;    // in a row the time of day, or the elapsed time of a compact activity
    Node* clockRow = nullptr; // date and time; hidden with both, so it takes no gap
    Label* weekday = nullptr; // lane pill caption above the day number
    Glyph* callGlyph = nullptr;
    Box* recordDot = nullptr; // lane pill: the red dot of a compact recording
    Box* divider = nullptr;
    Box* between = nullptr; // in a row with live pills: the hairline of "04:12 | 14:20"
    Flex* iconCircle = nullptr;
    Glyph* icon = nullptr;
    Label* iconLetter = nullptr; // a caller stands for the call: a phone in a coloured circle reads as Answer
    Label* title = nullptr;
    Label* subtitle = nullptr;
    ProgressBar* progress = nullptr;
    Button* textAction = nullptr;
    Button* action = nullptr;
    Button* third = nullptr;
    Button* secondary = nullptr;
    Flex* transport = nullptr;
    Button* speed = nullptr;
    Button* back = nullptr;
    Button* pause = nullptr;
    Button* forward = nullptr;
    Flex* speedBalance = nullptr; // as wide as the speed, so the controls sit in the middle
    Flex* meter = nullptr;
    std::array<Box*, 6> meterBar{};
    Image* hoverArt = nullptr;
    Node* hoverArtPlaceholder = nullptr;
    Label* hoverTitle = nullptr;
    Label* hoverArtist = nullptr;
    Button* hoverStatus = nullptr; // a resting status's glyph on the music card; opens the activity
    Button* prev = nullptr;
    Button* playPause = nullptr;
    Button* next = nullptr;
    Label* idleTime = nullptr;
    Label* idleDate = nullptr;
    Label* idleEvent = nullptr;
    Glyph* osdGlyph = nullptr;
    ProgressBar* osdBar = nullptr;
    ProgressBar* hoverProgress = nullptr;
    Timer hoverTick; // moves it a pixel at a time
    Label* osdValue = nullptr;
    Button* osdUndo = nullptr;
    Glyph* bannerGlyph = nullptr;
    Flex* bannerCircle = nullptr;
    Image* bannerImage = nullptr;
    std::string bannerIconKey; // banner id, icon and entry the icon node shows
    Label* bannerApp = nullptr;
    Label* bannerTime = nullptr;
    Label* bannerTitle = nullptr;
    Label* bannerBody = nullptr;
    Flex* bannerProgressRow = nullptr;
    ProgressBar* bannerProgress = nullptr;
    Node* bannerActionRow = nullptr;
    Node* bannerButtons = nullptr;
    Flex* bannerReplyField = nullptr;
    Input* bannerReplyInput = nullptr;
    Node* bannerReplyNote = nullptr;
    Glyph* bannerReplyNoteGlyph = nullptr;
    Label* bannerReplyNoteLabel = nullptr;
    std::array<Button*, 3> bannerActions{};
    Button* bannerClose = nullptr;
    // The edges of the banners that wait behind the shown one, nearest first: a strip that clips a card.
    struct BannerPeek {
      Node* strip = nullptr;
      Box* card = nullptr;
    };
    std::array<BannerPeek, 2> bannerPeeks{};
    bool bannerHover = false;
    // The pointer is over the island (its card or any button on it), whatever face it shows.
    bool pointerOver = false;
    LayerShellKeyboard shellKeyboard = LayerShellKeyboard::None; // what keyboard reach asks of this surface
    bool bannerCloseOn = false; // the close button is shown or fading in
    IslandBannerSwap bannerSwap;
    AnimationManager::Id bannerSwapId = 0;
    std::uint32_t pressedBanner = 0; // BannerItem::card of the banner drawn at the last press
    std::string artUrl;
    std::string hoverArtUrl;
    MorphDriver morph{Face::Rest};
    // mediaGroup, callGlyph, recordDot, date, between, time, divider, micDot, cameraDot, screenDot.
    std::array<RestPart, kRestParts> restParts{};
    AnimationManager::Id restChangeId = 0; // the running rest change; 0 = none
    float restChange = 1.0F;               // its spring value, 0..1 with overshoot
    float restSpan = 0.0F;                 // what the pill's width gains in it
    float titleFrom = 1.0F;                // the song title's opacity as it began: 0 for a new song
    float barsFrom = 0.0F;                 // where its waveform was drawn from its place in the music part
    bool restLaidOut = false;              // the rest content has places to start a change from
    bool hovered = false;
    bool hoverMedia = false; // latched when the hover starts, so a pause does not swap the face under the pointer
    bool privacyOpen = false; // a tap on the privacy dots opened the card of who captures
    bool onPrivacyDots = false; // the pointer rests on the dots: the hover face waits, so the dots stay to be tapped
    std::vector<island_privacy::Row> privacyRows;
    struct PrivacySlot {
      Node* row = nullptr;
      Flex* iconBg = nullptr;
      Glyph* icon = nullptr;
      Label* title = nullptr;
      Label* detail = nullptr;
      Button* stop = nullptr;
    };
    std::array<PrivacySlot, island_privacy::kMaxRows> privacySlots{};
    Timer collapse;
    Timer point; // a pointer that only brushes past the pill opens nothing
    float reveal = 1.0F; // 0..1 from `from` to `to`
    FacePresence<kFaceCount> presence{static_cast<std::size_t>(Face::Rest)};
    std::array<Rect, kFaceCount> leftRect{}; // each face's card when it last began to leave
    float restMix = 1.0F; // how much the rest pill's material shows over the live tint, and its value at the last begin
    float restMixFrom = 1.0F;
    float osdProgress = 0.0F;
    float dragOffset = 0.0F; // banner swipe: surface translate along dragAxis, logical px (negative = up)
    BannerSwipeAxis dragAxis = BannerSwipeAxis::Undecided;
    float dragStartX = 0.0F; // pointer press, logical px; a scroll travels from 0
    float dragStartY = 0.0F;
    float dragTravelX = 0.0F; // scroll travel since the first scroll event
    float dragTravelY = 0.0F;
    bool axisInverted = false; // of the axis event being dispatched (PointerEvent::axisInverted)
    desk::motion::VelocityTracker dragSpeed; // of dragOffset
    std::uint32_t dragAt = 0;                // InputClock time of the last position in dragSpeed
    Timer scrollEnd;                         // the scroll drag releases when its events stop
    std::optional<desk::motion::Spring> dragSpring; // engaged while a released card settles, stepped by frame ticks
    bool dragging = false;
    bool dragMoved = false;
    bool dragDismiss = false;
    // P8, P9: a banner in the corner comes in over the screen's end and leaves over it, on dragSpring.
    enum class Slide : std::uint8_t { None, In, Out };
    Slide slide = Slide::None;
    bool slideStarts = false; // its first frame: the time since the last one was spent at rest
    std::uint32_t dragBannerId = 0; // BannerItem::card
    AnimationManager::Id osdAnimId = 0;
    Rect from;
    Rect to;
    Rect cur;
    bool shapeInit = false;
    std::optional<Rect> dskTarget;
    Timer driverReaper;
    double dskLevel = 0.0; // last elevation level sent (protocol version 4)
    float dskOpacity = 1.0F; // last surface opacity sent (the bar's auto-hide fade at rest)
    std::uint32_t outputName = 0;
    shell::ChromeTransition::Id transitionId = 0;
    // The compositor is fading this surface in: prepareFrame must not send an opacity that would cancel it.
    bool arriving = false;
    Timer arrivalTimer;
    bool compositorTint = false; // the compositor draws the glass tint; the fills paint nothing
    // dsk v32 (roleGlass): the pill and its cards are bar glass, a banner is notice glass, and an OSD keeps the glass
    // of the face it covers. Each face shows the ink of its own role.
    glass::Role cardRole = glass::Role::Bar;
    glass::Role osdRole = glass::Role::Bar;
    GlassInk barInk;
    GlassInk noticeInk;
  };

  // What a tap on a banner does: the message's action or target; another app's without one opens that app; the shell's
  // own without one ends the banner.
  enum class Tap : std::uint8_t { Invoke, App, End };

  struct BannerItem {
    std::uint32_t id = 0;
    std::string title;
    std::string body;
    Tap tap = Tap::End;
    std::string appName;
    std::string sentName; // the app name as sent, to find the app by
    AppMute app; // the app as the quiet menu holds it
    std::optional<float> progress; // 0..1: a bar under the text
    std::string time;
    std::string icon;
    std::string desktopEntry;
    NotificationImage imageData;
    // (key, label) of the notification's actions besides "default", at most 3: §9.2 action buttons.
    std::vector<std::pair<std::string, std::string>> actions;
    // The notification's own timeout, run while the banner shows; 0: it stays until acted on, closed or swiped away.
    std::int32_t timeoutMs = 0;
    // Above Normal: shows over a fullscreen window and always has its close button.
    BannerRank rank = BannerRank::Normal;
    bool danger = false; // draws the danger tile: a critical notification, not an alarm
    bool respectsDnd = true;
    std::string thread; // the chat this message belongs to; empty: none
    std::uint32_t card = id; // the same while one chat keeps the card
    std::uint32_t count = 1; // messages of the chat since its card came
    [[nodiscard]] bool adds(const BannerItem& shown) const { return !thread.empty() && thread == shown.thread && body != shown.body; }
  };

  void refreshNow();
  void ensureSurfaces();
  [[nodiscard]] std::optional<CenterIslandSpace> spaceOf(wl_output* output, bool corner) const;
  void destroySurfaces();
  [[nodiscard]] shell::ChromeTransition::Hooks transitionHooks();
  // Takes a dropped surface out of every path; it fades out when `animate`, otherwise it is destroyed at once.
  void retireInstance(std::unique_ptr<Instance> instance, bool animate);
  [[nodiscard]] bool animateRetiringOut(shell::ChromeTransition::Id id, shell::ChromeTransition::Finish finish);
  void beginArrival(Instance& instance);
  void prepareFrame(Instance& inst, bool needsUpdate, bool needsLayout);
  void buildScene(Instance& inst, float width, float height);
  // The banner's §9.2 action buttons (hidden until a banner has actions); the first is the primary capsule.
  std::unique_ptr<Node> bannerActionRow(Instance& inst);
  void bannerAction(Instance& inst, std::size_t index);
  // The banner's Copy code action: the code to the clipboard, kept out of clipboard history; the banner stays.
  void copyBannerCode();
  // A banner's inline reply (rulebook §9.2): Typing shows the field on one island, Sent and Failed the note that
  // replaces it for component.notification.sent_ms. Only setReplyPhase changes the phase.
  enum class ReplyPhase : std::uint8_t { Off, Typing, Sent, Failed };
  struct Reply {
    std::uint32_t id = 0;
    ReplyPhase phase = ReplyPhase::Off;
    Instance* inst = nullptr;
    // The island surface has the keyboard; the field holds the banner only then.
    bool focused = false;
    LayerShellKeyboard keyboard = LayerShellKeyboard::None; // what the field asks of its surface
    bool behind = false; // another banner is in front of it: the field leaves the keyboard alone (syncReply)
  };
  [[nodiscard]] bool replyTakesKeys() const noexcept {
    return !m_reply.behind && (m_reply.phase == ReplyPhase::Typing || m_reply.phase == ReplyPhase::Failed);
  }
  // Whose keyboard mode an island surface has; syncKeyboard alone writes it.
  enum class KeyboardOwner : std::uint8_t { None, ReplyField, ShellFocus };
  [[nodiscard]] KeyboardOwner keyboardOwner(const Instance& inst) const;
  void syncKeyboard(Instance& inst);
  void rowsChanged();
  void startReply(Instance& inst);
  void onKeyboardFocus(wl_surface* surface, bool entered);
  void sendReply(const std::string& text);
  void setReplyPhase(ReplyPhase phase, Instance* inst = nullptr);
  // The reply ends when its banner left the island (ended, dropped or closed by its app).
  void syncReply();
  // The banner timeout pauses while the pointer is over the banner or the queue holds it.
  void syncBannerPause();
  void startOsdTimer();
  void syncOsdPause();
  // Tells the activity whether a pointer or the keyboard is on its card.
  void syncActivityHold();
  // True when the card must be filled with m_banner now; false while the text of the banner before it still leaves.
  bool syncBannerSwap(Instance& inst);
  // The card draws m_banner, so its buttons act on what the user reads.
  [[nodiscard]] bool drawsBanner(const Instance& inst) const;
  void applyContent(Instance& inst);
  // P7a: after the rest parts took their target visibility, before layout. `before` holds where each part was drawn.
  // Returns true when a change starts; the leaving parts stay drawn out of the layout.
  bool prepareRestChange(Instance& inst, const std::array<RestPart, kRestParts>& before, bool lane, bool newSong);
  void startRestChange(Instance& inst, float lastRestWidth);
  void applyRestChange(Instance& inst);
  void endRestChange(Instance& inst);
  void syncAppearance(Instance& inst);
  void applyReveal(Instance& inst, float reveal);
  void animateReveal(Instance& inst, Face face, float velocity);
  void bannerDragStart(Instance& inst, float x, float y);
  void bannerDragMove(Instance& inst, float x, float y);
  void bannerDragTravel(Instance& inst, float dx, float dy);
  // `at`: when the hand let go.
  // `at`: the InputClock time at which the hand let go.
  void bannerDragEnd(Instance& inst, std::uint32_t at);
  static void pushDragSpeed(Instance& inst, float offset);
  // Px per second.
  [[nodiscard]] static float bannerDragSpeed(const Instance& inst, std::uint32_t at);
  [[nodiscard]] bool bannerScroll(Instance& inst, const InputArea::PointerData& d);
  void setBannerHover(Instance& inst, bool hover);
  // Banner hover (close button, paused timeout) follows the pointer and the face: called on enter and leave, and when a
  // banner starts under a pointer that already rests on the island.
  void syncBannerHover(Instance& inst);
  void syncBannerClose(Instance& inst, bool animate = true);
  void closeBanner();
  // The secondary click on a banner: quiet its app.
  void openQuietMenu(Instance& inst, float x, float y);
  // How many edges show behind the banner of this island, and their places under (over, on a bottom bar) its card.
  [[nodiscard]] std::size_t bannerPeekCount(const Instance& inst) const;
  void placeBannerPeeks(Instance& inst);
  void syncPeekGlass(Instance& inst, std::size_t count);
  // `speed`: px/ms along the drag's axis.
  void startBannerSpring(Instance& inst, bool dismiss, float speed);
  void stepBannerSpring(Instance& inst, float deltaMs);
  void slideBanner(Instance& inst, bool in);
  void springSlide(Instance& inst, double speed); // from dragOffset to where `slide` ends
  void finishSlide(Instance& inst);
  [[nodiscard]] bool bannerDragStale(const Instance& inst) const;
  void finishBannerDrag(Instance& inst, bool dismiss);
  void applyBannerOffset(Instance& inst, float offset);
  // The signed dismissal end of dragAxis, logical px: up leaves one row on the output, right one column.
  [[nodiscard]] float bannerLimit(const Instance& inst) const;
  void updateFace(Instance& inst);
  // Nothing shows and nothing moves: the next card may take another place.
  [[nodiscard]] static bool atRest(const Instance& inst);
  // Gives a banner that is about to open in the corner its place there.
  void placeInCorner(Instance& inst);
  // The clip, the shapes and the scene stand at rest at once.
  void snapToRest(Instance& inst);
  void applyLayer(Instance& inst);
  void updateAllFaces();
  [[nodiscard]] Face desiredFace(const Instance& inst) const;
  [[nodiscard]] bool hidesBanner(const Instance& inst) const;
  [[nodiscard]] static bool showsBanners(const Instance& inst) { return inst.corner || !inst.bannersApart; }
  // The activity hides the banner on every island, so the banner timer pauses.
  // False where the bar shows running things in its own live places; a ringing call still comes as a card.
  [[nodiscard]] bool showsActivity(const Instance& inst) const;
  [[nodiscard]] bool bannerCovered() const;
  // An open panel lies where this island shows a normal banner.
  [[nodiscard]] bool underOpenCard(const Instance& inst) const;
  // True when the clip moved (animated or jumped); `continueMirror`: a mirrored morph was running before this change.
  bool syncDsk(Instance& inst, bool animate, bool continueMirror);
  // The glass tint of `face`: the pill material at rest, the sheet tint expanded; alpha 0 when the shell paints it.
  [[nodiscard]] DskSurfaceClient::Value islandTint(const Instance& inst, Face face) const;
  [[nodiscard]] static bool roleGlass(const Instance& inst);
  // The property that carries the card's look into `face` on the spring of its clip: the role, or the tint before v32;
  // nullopt when the measured tone sets the tint.
  struct CardLook {
    DskSurfaceClient::Property property;
    DskSurfaceClient::Value value;
  };
  [[nodiscard]] std::optional<CardLook> cardLook(const Instance& inst, Face face) const;
  void showInks(Instance& inst, bool animate = false);
  void startMirror(Instance& inst, const Rect& target, bool grow, bool continueFrom);
  void stepMirror(Instance& inst);
  [[nodiscard]] AnimationManager::Id startMirrorDriver(Instance& inst);
  // A driver that ended on its own ends its morph at the target.
  void driverDone(Instance& inst, AnimationManager::Id driver);
  struct MorphHost;
  // The running morph opens a banner from nothing in the corner, or closes it there.
  [[nodiscard]] static bool alone(const Instance& inst);
  [[nodiscard]] static bool mirrored(const Instance& inst);
  // The morph just settled: the layer, elevation and swipe offset of the shown face.
  void finishReveal(Instance& inst);
  [[nodiscard]] static bool inLane(const Instance& inst);
  // The clock pill of a bar row with live pills beside it: what runs rests in it, and the pointer opens its card.
  [[nodiscard]] static bool sharesRow(const CenterIslandSpace& space);
  // A full-width bar shows the song in its own live places.
  [[nodiscard]] static bool barPlays(const CenterIslandSpace& space);
  // The width the pills beside the clock stand clear of, on each frame that moves it.
  void tellBar(Instance& inst);
  [[nodiscard]] static float surfaceWidth(const Instance& inst);
  [[nodiscard]] static float surfaceHeight(const Instance& inst);
  // The bars' box height: the art beside them in the row, the level group in the lane.
  [[nodiscard]] static float barsHeight(const Instance& inst);
  [[nodiscard]] static std::int32_t surfaceMargin(const Instance& inst, const CenterIslandSpace& space);
  [[nodiscard]] static std::uint32_t islandAnchor(const CenterIslandSpace& space);
  // Layer margins: top, right, bottom, left.
  [[nodiscard]] static std::array<std::int32_t, 4> surfaceMargins(const Instance& inst, const CenterIslandSpace& space);
  [[nodiscard]] static std::int32_t endMargin(const Instance& inst, const CenterIslandSpace& space);
  // The tallest card and the edges of the ones behind it, logical px.
  [[nodiscard]] static float cornerCardHeight(const Instance& inst);
  [[nodiscard]] static float endPad(const Instance& inst);
  [[nodiscard]] Rect faceRect(const Instance& inst, Face face) const;
  // faceRect, but the outgoing face of a running morph keeps the card it had when the morph began.
  [[nodiscard]] Rect cardRect(const Instance& inst, Face face) const;
  void hoverEnter(Instance& inst);
  void hoverLeave(Instance& inst);
  // Closes the hover card now, without the collapse delay.
  void endHover(Instance& inst);
  // The hover face, when there is one to show.
  void openHover(Instance& inst);
  // The rest pill's divider and privacy dots, as a tap target at least a control wide, in scene coordinates.
  [[nodiscard]] std::vector<island_privacy::Row> privacyRowsNow();
  [[nodiscard]] bool hitsPrivacyDots(const Instance& inst, float sceneX, float sceneY) const;
  std::unique_ptr<Node> privacyFace(Instance& inst);
  void layoutPrivacy(Instance& inst, Renderer& renderer);
  void stopPrivacyRow(Instance& inst, std::size_t index);
  void loadArt(Instance& inst, Renderer& renderer, const std::string& artUrl);
  void syncBars();
  void stepBars(Instance& inst, float deltaMs);
  void requestBarTicks();
  void syncBarShapes(Instance& inst);
  [[nodiscard]] static bool laneGlass(const Instance& inst);
  [[nodiscard]] static bool rowGlass(const Instance& inst);
  // The activity rests as a compact face (LiveActivity::since and compact) on this island.
  [[nodiscard]] bool compactActivity(const Instance& inst) const;
  [[nodiscard]] bool restingStatus(const Instance& inst) const;
  // Runs the 1 s elapsed-time refresh while any island shows a compact activity; on every activity or island change.
  void syncElapsedTimer();
  // The lane pill as a sheet's source, so the sheet sits beside the bar at the island's top; nullopt in a bar row.
  [[nodiscard]] std::optional<SheetSource> sheetSource(const Instance& inst, Face face) const;
  // Where the surface stands on its output; empty while there is none.
  [[nodiscard]] std::optional<std::pair<float, float>> surfaceOrigin(const Instance& inst) const;
  void tellPointer(const Instance& inst, shell::BarPointer event, float x, float y) const;
  // The lane pill's glass shape: at the pill while `shown`, else no clip.
  void syncLanePill(Instance& inst, bool shown) const;
  void syncContentRegion(Instance& inst, bool shown, std::optional<Rect> pill) const;
  // The card shape follows `face`: grown from the pill to its card, or shrunk back into the pill and then cleared.
  // `grow`: the target is larger than the last one, so the morph runs on the expand spring.
  void syncLaneCard(Instance& inst, Face face, bool jump, bool continueMirror, bool grow);
  void syncRowCard(Instance& inst, Face face, bool jump, bool continueMirror, bool grow);
  std::function<void(std::uint32_t)> mirrorStart(Instance& inst, std::uint32_t generation, bool continueMirror);
  [[nodiscard]] bool restUnderFullscreen(const Instance& inst) const;
  [[nodiscard]] bool fullscreenOn(const Instance& inst) const;
  [[nodiscard]] bool everyIslandFullscreen() const;
  // The settled rest pill faded out with the bar's auto-hide: nothing draws, loops or takes input.
  [[nodiscard]] static bool restHidden(const Instance& inst);
  [[nodiscard]] bool realSpectrum() const;
  [[nodiscard]] bool barsDrawn(const Instance& inst, bool real) const;
  [[nodiscard]] bool barsLoop(const Instance& inst, bool real) const;
  void syncHoverProgress(Instance& inst);
  using Queue = IslandQueue<BannerItem, OsdContent>;
  void apply(Queue::Step step);
  // Holds the reply's banner while it has a focused draft or shows Sent or Couldn't send; a covered banner keeps its
  // hold until it is back.
  [[nodiscard]] Queue::Step holdStep();
  void startBannerTimer(std::chrono::milliseconds delay);
  void endBanner();
  // The user closed or acted on the shown banner: it ends as endBanner does, and the caller closes its notification
  // (Dismissed) or hands it back with popupEnded. Call only while a banner shows; returns its id.
  std::uint32_t takeBanner();
  void syncVisibility();

  WaylandConnection* m_wayland = nullptr;
  ConfigService* m_config = nullptr;
  RenderContext* m_renderContext = nullptr;
  VisibilityCallback m_visibilityCallback;
  SpaceProvider m_spaceProvider;
  SpaceProvider m_bannerSpace;
  TakenProvider m_cornerTaken;
  std::function<void(wl_output*, bool)> m_cover;
  std::function<void(const shell::PointerOnBar&)> m_pointer;
  std::function<void(wl_output*, float, float)> m_clockWidth;
  std::function<PipeWireService*()> m_pipewire;
  PrivacyActions m_privacyActions;
  std::function<MprisService*()> m_mpris;
  std::string m_date;
  NotificationManager* m_notifications = nullptr;
  ClipboardService* m_clipboard = nullptr;
  // The banner whose Copy code action was taken: its button reads "Copied" while the banner shows.
  std::uint32_t m_copiedBanner = 0;
  OpenCallback m_open;
  std::function<void(const std::string&, const std::string&)> m_openPlayer;
  std::function<bool()> m_hoverGate;
  HttpClient* m_http = nullptr;
  std::function<PipeWireSpectrum*()> m_spectrum;
  CalendarService* m_calendar = nullptr;
  std::uint64_t m_spectrumListener = 0;
  std::unordered_set<std::string> m_pendingArt;
  std::string m_minute;
  bool m_barsPlaying = false;
  Timer m_osdTimer;
  Timer m_bannerTimer;
  std::chrono::steady_clock::time_point m_bannerDeadline;
  // A banner whose timeout a hover or a held reply paused, with the time it had left.
  struct BannerPause {
    std::uint32_t id = 0;
    std::chrono::milliseconds left{0};
  };
  std::optional<BannerPause> m_bannerPausedFor;
  Reply m_reply;
  Timer m_replyTimer;
  std::function<void()> m_rowsChanged;
  Signal<wl_surface*, bool>::ScopedConnection m_keyboardFocusConn;
  Queue m_queue;
  // Read-only views: only m_queue changes the OSD and the banners.
  const std::optional<OsdContent>& m_osd = m_queue.osd();
  const std::optional<BannerItem>& m_banner = m_queue.banner();
  std::size_t m_waiting = 0; // banners behind the shown one at the last apply()
  Timer m_callTimer;
  IconResolver m_iconResolver;
  std::unique_ptr<ContextMenuPopup> m_quietMenu;
  void openSpeedMenu(Instance& inst);
  static void placeLevels(Instance& inst, const std::array<float, 6>& levels);
  std::function<void(const std::string&, const std::string&)> m_openSender;
  int m_notificationToken = -1;
  // Ids the island showed as a banner: their later updates never raise a toast.
  std::unordered_set<std::uint32_t> m_consumed;
  std::optional<LiveActivity> m_activity;
  // Kept while the island shrinks after the activity ended.
  LiveActivity m_shown;
  std::unordered_set<wl_output*> m_visibleOutputs;
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  bool m_refreshScheduled = false;
  std::vector<std::unique_ptr<Instance>> m_instances;
  // Surfaces a look change dropped while they fade out; never searched by lookups. m_transition is declared after
  // the list it destroys from.
  shell::ChromeLeaving<Instance> m_retiring;
  shell::ChromeTransition m_transition;
  TransitionPredicate m_transitionPredicate;
  std::vector<wl_output*> m_fullscreenOutputs;
  bool m_underEditor = false;
};
