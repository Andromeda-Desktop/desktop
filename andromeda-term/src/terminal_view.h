#pragma once

#include "platform/drop_target.h"

#include "content_view.h"
#include "context_row.h"
#include "osc52_grant.h"
#include "link_finder.h"
#include "core/shown_timer.h"
#include "core/timer_manager.h"
#include "pty_session.h"
#include "session_list.h"
#include "settings.h"
#include "ui/themes/theme_store.h"
#include "terminal_find.h"
#include "render/core/color.h"
#include "ui/palette.h"
#include "ui/theme_palette.h"
#include "render/animation/animation_manager.h"
#include "render/scene/input_area.h"
#include "render/scene/input_dispatcher.h"
#include "render/scene/terminal_grid_node.h"
#include "design_tokens.h"
#include "render/scene/text_input_client.h"
#include "ui/controls/multi_click.h"
#include "ui/controls/wheel_gain.h"
#include "render/scene/tooltip_content.h"

#include <array>
#include <mutex>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

class InputArea;
class Node;
class Renderer;
class RectNode;
class Scrollbar;
struct KeyboardEvent;
class TextureManager;
class ThumbnailService;

namespace term {

  class KittyImages;

  // The shell runs on another host: an ssh-like command or a container shell, or a remote OSC 7.
  struct Remote {
    enum class Kind : std::uint8_t { Ssh, Container };
    Kind kind = Kind::Ssh;
    std::optional<std::string> host; // empty until the command line or a remote OSC 7 names it
  };

  // NAME=value pairs every session gets on top of the base environment: TERM, COLORTERM, TERM_PROGRAM, TERMINFO_DIRS.
  [[nodiscard]] std::vector<std::string> terminalEnv();
  // file://host/path (percent-escaped) to a local path; a bare path comes back as is.
  [[nodiscard]] std::string pathFromFileUri(std::string_view uri);
  namespace themes = desk::themes;
  // The alpha of the grid background: 0 over a theme scene, the Sheet glass tint on glass content, else 1.
  [[nodiscard]] float backgroundAlpha(const Settings& settings, const themes::ThemeSpec& theme);
  // The plane a session's content lies on: the theme's view colour at backgroundAlpha.
  [[nodiscard]] ColorSpec contentSurface(const Settings& settings, const themes::ThemeSpec& theme);
  // The grid font family list: the user's font, else the theme's, then the mono token.
  [[nodiscard]] std::string gridFont(const Settings& settings, const themes::ThemeSpec& theme);

  // One terminal session drawn as a andromeda-ui cell grid. The app window and the Files pane both host it.
  // All methods run on the UI thread; the session's IO thread only wakes it.
  class TerminalView final : public ContentView, private TextInputClient {
  public:
    struct Host {
      // New terminal state is ready: ask for a frame tick that calls frame().
      std::function<void()> requestFrame;
      std::function<void()> playBell; // the bell setting is Sound
      std::function<void()> bellRang; // any bell setting but Off, once per bell interval
      std::function<void(bool)> secretInput; // the program reads a password (echo off), or stopped
      // Null until GL is attached: the scene builds before EGL is up.
      std::function<TextureManager*()> textures;
      // Image thumbnails for the link hover preview; null shows text only.
      ThumbnailService* thumbnails = nullptr;
      // outOfMemory: systemd-oomd stopped the programs; the view shows why, so the host keeps it open.
      std::function<void(int status, bool outOfMemory)> exited;
      // Current keyboard modifiers (KeyMod bits): pointer events carry none.
      std::function<std::uint32_t()> modifiers;
      // Post a desktop notification: a long command finished while the grid had no focus (OSC 133), or the
      // program asked (OSC 9 / 777 / 99). clicked gets the activation token and button (0: the body).
      std::function<void(const Notice& notice, std::function<void(const std::string& token, int button)> clicked,
                         std::function<void()> closed)>
          notify;
      std::function<void(const std::string& token)> focus; // show this view in its window and raise it (a notice click)
      // Optional window-only fallback for a notification that outlives its view; must guard the window lifetime.
      std::function<void(const std::string& token)> focusAfterClose;
      std::function<void(const std::string& key)> closeNotice; // OSC 99 p=close for a Notice::key
      // A paste with a newline into a program without bracketed paste: run paste after the user agrees.
      std::function<void(const std::string& text, std::function<void(bool)> answer)> confirmPaste;
      // A program asks to read the clipboard (OSC 52) for the first time in this session: decide(true) allows it.
      std::function<void(std::function<void(bool allow)> decide)> confirmClipboardRead;
      // The program set its title (OSC 0 / 2).
      std::function<void(std::string title)> titleChanged;
      // OSC 133: a command started running / ended (exit code when the shell reports one).
      std::function<void(const std::string& command)> commandStarted;
      std::function<void(std::optional<int> exitCode)> commandEnded;
      // The running command started or stopped printing (CommandOutput: Active / Quiet).
      std::function<void(CommandOutput output)> commandOutput;
      // The shell reported a new working directory (OSC 7); a local path.
      std::function<void(const std::string& cwd)> cwdChanged;
      // The shell moved to another host (remote: none = this machine); moved is false when only the host name was learned.
      std::function<void(const std::optional<Remote>& remote, bool moved)> hostChanged;
      // Ctrl+click on a link: an http(s), mailto or file URI.
      std::function<void(const std::string& uri)> openUri;
      // Right click not taken by mouse reporting, in scene coordinates.
      std::function<void(float sceneX, float sceneY)> contextMenu;
      // The pointer entered this view.
      std::function<void()> pointerEntered;
      // Find results changed: match count and the current match (1 = newest), while find is open.
      std::function<void(std::size_t total, std::optional<std::size_t> current, FindError error)> findChanged;
      // The alpha of the backing behind text over a theme scene (AppWindow::sceneTextBacking); null = none.
      std::function<float()> textBacking;
      // The window's shown gate (AppWindow::shownTimers): the 1 Hz context tick waits while nobody sees the window.
      ShownTimers* shownTimers = nullptr;
      Settings settings;
      themes::ThemeSpec theme = themes::Theme::System;
    };

    explicit TerminalView(Host host);
    ~TerminalView() override;
    TerminalView(const TerminalView&) = delete;
    TerminalView& operator=(const TerminalView&) = delete;

    bool start(std::vector<std::string> argv, std::string cwd, const std::vector<std::string>& extraEnv = {});
    // Takes over a session whose terminal process died; false when the holder no longer has it.
    bool reattach(std::uint64_t heldId);
    // After reattach, once the host knows the session: the folder and the running command as the holder has them. The
    // replayed output has their marks only when the stored snapshot does not cover them; marks it has come later and win.
    void restoreContext(const holder::SessionInfo& held);

    // uiScale: logical px per design px; deviceScale: buffer px per logical px. The GL context is current.
    std::unique_ptr<Node> build(Renderer& renderer, float uiScale, float deviceScale, float width, float height) override;
    // The view got a new size (logical px): resizes the grid and the PTY.
    void setSize(float width, float height) override;
    // Pulls the terminal state into the grid. Call with the GL context current, once per frame tick.
    void frame() override;
    // Preferences changed: font, theme, cursor, scrolling and notifications apply at once.
    void applySettings(const Settings& settings, const themes::ThemeSpec& theme);
    // The background as the grid draws it, with its alpha.
    [[nodiscard]] ColorSpec surface() const override;
    [[nodiscard]] float backgroundAlpha() const;
    // The shell's working directory (OSC 7); empty until it reports one.
    [[nodiscard]] const std::string& cwd() const noexcept { return m_cwd; }
    // One cell in logical px; 0 before the grid is built.
    [[nodiscard]] float cellWidth() const noexcept;
    [[nodiscard]] float cellHeight() const noexcept;
    // Its nodes were freed with the window's scene: until the next build the view has none, as before the first.
    void sceneDestroyed() override {
      if (m_bellAnim != 0 && m_area != nullptr && m_area->animationManager() != nullptr) {
        m_area->animationManager()->cancel(m_bellAnim); // its callbacks touch m_bellFlash, freed with the scene
      }
      m_bellAnim = 0;
      m_bellFlash = nullptr;
      m_contextTick.stop(); // it reads the grid; the next build's syncContext starts it again
      m_dragScroll.stop(); // it reads the grid; the next drag motion past an edge starts it again
      m_dragScrollRows = 0.0F;
      m_context.reset(); // it holds the freed grid; frame() applies its pending rows before the next build
      m_pill = nullptr;
      m_pillGrid.reset();
      m_pillStopped = false;
      m_grid = nullptr;
      m_area = nullptr;
      m_linkAnchor = nullptr;
      m_linkLetters.reset();
      m_linkLettersTimer.stop();
    }
    // The output buffer scale changed: the next frame reloads the glyph atlas at this scale.
    void setDeviceScale(float deviceScale) override;

    // A key for the program, or Ctrl+Shift+C/V (copy the selection, paste); false when the window should handle
    // it (Super, other Ctrl+Shift chords, keys pressed before the grid had focus).
    bool key(const KeyboardEvent& event) override;
    // Runs a grid action ([keybindings]: copy, paste, scroll, prompt jumps); false for the window's actions.
    bool runAction(Action action);
    [[nodiscard]] bool hasSelection();
    // The link (OSC 8 or a detected URL or path) under a scene point.
    [[nodiscard]] std::optional<std::string> linkUnder(float sceneX, float sceneY);
    // The window gained or lost activation. Focus = the grid has keyboard focus in an active window: a solid
    // cursor and focus reports (mode 1004); otherwise a hollow cursor.
    void setWindowActive(bool active) override;
    // Find over the screen and scrollback; an empty query clears the hits.
    void setFindQuery(const std::string& query, FindOptions options);
    // older: toward history (Enter); else toward the prompt (Shift+Enter).
    void findStep(bool older);
    void closeFind();
    // What findChanged reported last: a rebuilt find bar reads it here.
    struct FindStatus {
      std::size_t total = 0;
      std::optional<std::size_t> current; // 1-based
      FindError error = FindError::None;
    };
    [[nodiscard]] FindStatus findStatus();
    // The program the session started (the shell, or an app's own), by file name; empty when unknown.
    [[nodiscard]] const std::string& programName() const noexcept { return m_program; }
    // A drop on the grid: text/uri-list as shell-quoted paths, any other type as text, both through paste.
    void pasteDrop(const std::string& mime, const std::string& data, DropReceipt done);
    // Screen and scrollback as plain text, soft wraps joined.
    [[nodiscard]] std::string scrollbackText();
    enum class TextExtent : std::uint8_t { Screen, All, Selection, LastOutput };
    // Plain text, soft wraps joined. Screen: the rows the program draws on; LastOutput: the last finished command's.
    [[nodiscard]] std::string text(TextExtent extent);
    // To the program as typed bytes, or as a paste: bracketed when the program asked for it, with no confirm sheet.
    void sendText(const std::string& text, bool paste);
    // Secure keyboard entry: keys reach the program as raw keys, never through the input method.
    void setSecureInput(bool secure, InputDispatcher& input);
    // Rebinds the view to another window (Move to new window); the session keeps running.
    void setHost(Host host) { m_host = std::move(host); }

    [[nodiscard]] InputArea* focusArea() const noexcept override { return m_area; }
    [[nodiscard]] TerminalView* terminal() noexcept override { return this; }
    [[nodiscard]] PtySession& session() noexcept { return m_session; }
    // A job other than the shell holds the terminal and the shell never sent an OSC 133 mark (sh, nu).
    [[nodiscard]] bool runsUnmarkedJob() const { return !m_marksSeen && m_session.foregroundJob(); }
    // The shell waits at its prompt: no command runs per OSC 133, or with no marks, no job holds the terminal.
    [[nodiscard]] bool atPrompt() const {
      return m_marksSeen ? std::holds_alternative<CommandIdle>(m_command) : !m_session.foregroundJob();
    }
    // The shell runs on another host (ssh, a container): its folders are not this machine's.
    [[nodiscard]] bool remote() const noexcept { return m_remote.has_value(); }

  private:
    // Redraw owed to the next frame tick: Dirty rows only, or All rows (the selection changed).
    enum class Redraw : std::uint8_t { None, Dirty, All };
    struct DragIdle {};
    struct DragSelecting {
      GhosttyPointCoordinate anchor; // viewport cell where the drag started
      TrackedRef anchorRef;          // the same cell, followed through scrolling; freed under the terminal lock
      bool moved = false;
      float startX = 0.0F;
      float startY = 0.0F;
      std::optional<std::string> link; // URI under a single press; a release without a drag opens it
    };
    struct CommandIdle {};
    struct CommandRunning {
      std::chrono::steady_clock::time_point start;
      std::string text;
      std::chrono::steady_clock::time_point lastOutput;
      CommandOutput output = CommandOutput::Active;
    };
    void refresh(bool all);
    // A command line (133;B to 133;C) in screen cells.
    struct CommandSpan {
      std::uint64_t y0, x0, y1, x1;
      // Its columns in a screen row; from == to: none.
      [[nodiscard]] std::pair<std::uint32_t, std::uint32_t> columns(std::uint64_t row) const;
    };
    struct Ink {
      std::uint32_t fg, bg;
      bool faint;
      std::uint32_t out;
    };
    std::array<Ink, 256> m_inks{}; // legible inks by a hash of their colours; the search for one takes 5 to 7 us
    std::uint32_t legible(std::uint32_t fg, std::uint32_t bg, bool faint);
    // Writes the preedit, underlined, into m_rowBuffer from column x; returns the columns it covers.
    int overlayPreedit(int x, std::uint32_t fg, std::uint32_t bg);
    void applyPalette();
    void scheduleRedraw(Redraw redraw);
    void setGridOrigin(float x, float y);
    void onMark(const CommandMark& mark);
    void noteCommandOutput();
    void armQuiet(std::chrono::milliseconds delay);
    void onBell();
    void updateCwd();
    void setCwd(const std::string& path);
    void setRemote(std::optional<Remote> remote);
    [[nodiscard]] GhosttyPointCoordinate cellAt(float localX, float localY) const;
    void pointerButton(std::uint32_t button, float localX, float localY, bool pressed, std::uint32_t time);
    void pointerMotion(float localX, float localY);
    void extendDrag(float localX, float localY);
    // Px the pointer sits above (negative) or below (positive) the grid rows; 0 inside.
    [[nodiscard]] float dragOvershoot() const;
    void dragScrollTick();
    void endDrag();
    // The press was cancelled (pointer left, scene rebuilt) and no release will come: the program gets one now.
    void releaseReportedButtons();
    bool wheel(const InputArea::PointerData& d);
    [[nodiscard]] bool mouseTracking();
    struct ContextKey {
      std::uint64_t generation = 0;
      std::uint64_t top = 0;
      int rows = 0;
      GhosttyTerminalScreen screen = GHOSTTY_TERMINAL_SCREEN_PRIMARY;
      std::uint16_t cols = 0;
      bool operator==(const ContextKey&) const = default;
    };
    ContextKey contextKey();
    void syncContext();
    // Rows of the viewport; the grid holds one more, the overscan row a pixel scroll shows below them.
    [[nodiscard]] int viewRows() const noexcept { return m_grid->rows() - 1; }
    // Scrolls by the viewport height less one row; negative pages go back into the scrollback.
    void scrollPage(int pages);
    // Viewport top in px from the top of the scrollback: ghostty scrolls whole rows, the grid origin the remainder.
    void setScrollPx(float px);
    void animateScroll(float target, const Tokens::Spring& spring, float velocity, bool spatial);
    void settleScroll();
    void stopScrollAnimation();
    // Sends the event to the program when it tracks the mouse; false when it does not.
    bool reportMouse(GhosttyMouseAction action, GhosttyMouseButton button, float localX, float localY,
                     std::uint32_t mods);
    [[nodiscard]] bool selectAround(GhosttyPointCoordinate cell, int count);
    void selectAll();
    void clearScrollback();
    void resetTerminal();
    void clearSelection();
    void scrollToBottom();
    [[nodiscard]] std::uint32_t modifiers() const;
    // Ctrl+hover: the link under the pointer gets an underline and the pointer cursor.
    struct HoverLink {
      std::vector<RowSpan> spans; // viewport rows, in text order
      std::string uri;
      std::string hint = {}; // see linkHint; links on screen only
      bool operator==(const HoverLink&) const = default;
    };
    // Keeps Sized on m_rowBuffer cells whose link is an OSC 66 run (viewport row y) and fills their size.
    void markSizedRuns(std::uint16_t y);
    [[nodiscard]] std::optional<HoverLink> linkAt(GhosttyPointCoordinate cell);
    // Every link on screen, in text order.
    [[nodiscard]] std::vector<HoverLink> linksOnScreen();
    [[nodiscard]] std::string programCwd(); // where a relative path the program printed starts
    // Links by letter: a letter stands on each link, and typing it opens the link; with Shift it copies the link.
    struct LinkLetter {
      HoverLink link;
      std::string letters;
      Node* chip = nullptr;
    };
    struct LinkLetters {
      std::vector<LinkLetter> links; // empty: the view says that there are none
      std::string typed;
      Node* layer = nullptr;
    };
    std::optional<LinkLetters> m_linkLetters;
    Timer m_linkLettersTimer; // takes the "no links" line away
    void toggleLinkLetters();
    void closeLinkLetters();
    // True when the key was for the letters; false after they closed for a key that belongs to the program.
    bool linkLetterKey(const KeyboardEvent& event);
    void typeLinkLetter(char letter, bool copy);
    void updateLink(bool ctrl, bool rescan = false);
    void clearLink();
    void applyLink(std::optional<HoverLink> next);

    // IME: commits go to the program; the preedit is drawn over the grid at the cursor.
    [[nodiscard]] TextInputState textInputState() const override;
    void textInputApplyEdit(const TextInputEdit& edit) override;
    void textInputResetPreedit() override;
    void textInputActivated(TextInputService& service) override;
    void textInputDeactivated(TextInputService& service) override;
    void programNotice(const Notice& notice);
    // m_host.notify with a click that raises the window that shows this view then, if the notice asks for focus.
    void notify(const Notice& notice, std::function<void(int button)> activated, std::function<void()> closed);
    std::string selectionText();
    void updatePointerShape(); // a link or pill wins over the program's shape (OSC 22)
    GhosttyMouseShape m_programShape = GHOSTTY_MOUSE_SHAPE_TEXT;
    static std::string formatText(GhosttyTerminal t, const GhosttySelection* selection); // null: the whole screen
    void jumpPrompt(int direction);
    void copyLastOutput();
    std::string lastOutputText();
    void copySelection();
    void publishSelection();
    void publishWord();
    void flushWordCopy();
    void dropWordCopy();
    void paste();
    void pasteText(std::string text, DropReceipt done = {});
    bool writePaste(std::string text, bool bracketed);
    bool bracketedPaste(); // the program asked for bracketed paste (DECSET 2004)

    Host m_host;
    void commitAtlas();
    static constexpr std::chrono::milliseconds kFirstAtlasRetryDelay{100};
    std::chrono::milliseconds m_atlasRetryDelay = kFirstAtlasRetryDelay; // doubles with each failed glyph upload on end
    Timer m_atlasRetryTimer; // one shot: asks for the frame that sends the glyphs again
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
    // OSC 52 read permission for this session, shared with the IO thread. The IO thread cannot read the clipboard: it
    // answers from the cache, which the UI thread fills on Allow, on each clipboard change and on window activation (a
    // primary selection from another app sends no change).
    struct ClipboardGrant {
      std::mutex mutex;
      Osc52Grant state = Osc52Grant::Undecided; // changed only through nextOsc52Grant
      std::string clipboard;
      std::string primary;
    };
    std::shared_ptr<ClipboardGrant> m_clipboardGrant = std::make_shared<ClipboardGrant>();
    void refreshClipboardCache();
    Signal<>::ScopedConnection m_clipboardChanged;
    PtySession m_session;
    GhosttyRenderState m_state = nullptr;
    GhosttyRenderStateRowIterator m_rows = nullptr;
    GhosttyRenderStateRowCells m_cells = nullptr;
    GhosttyKeyEncoder m_encoder = nullptr;
    GhosttyKeyEvent m_keyEvent = nullptr;
    GhosttyMouseEncoder m_mouseEncoder = nullptr;
    GhosttyMouseEvent m_mouseEvent = nullptr;
    std::uint32_t m_buttonsReported = 0; // bit per GhosttyMouseButton whose press went to the program
    GhosttyPointCoordinate m_motionCell{}; // last cell a motion report went out for
    float m_pointerX = 0.0F; // last pointer position, local px: wheel reports need one
    float m_pointerY = 0.0F;
    float m_wheelRemainder = 0.0F;
    WheelGain m_wheelGain; // the scrollback only: a program that takes the wheel counts its notches itself
    float m_reportPx = 0.0F; // finger travel not yet sent as wheel reports
    // Rest: the view sits on a whole row and follows ghostty. Finger: a touchpad tracks 1:1. Gliding: it slows down
    // freely after a release. Settling: a spring runs toward m_scrollTarget, a whole row.
    enum class ScrollMotion : std::uint8_t { Rest, Finger, Gliding, Settling };
    ScrollMotion m_scrollMotion = ScrollMotion::Rest;
    float m_scrollPx = 0.0F;
    float m_scrollTarget = 0.0F;
    std::uint64_t m_viewRow = 0; // the viewport row ghostty was last scrolled to
    AnimationManager::Id m_scrollAnim = 0;
    desk::motion::VelocityTracker m_fingerSpeed;
    MultiClick m_clicks;
    std::string m_wordCopy; // a double-clicked word waiting for copy-on-select until no triple click can follow
    Timer m_wordCopyTimer;
    std::variant<CommandIdle, CommandRunning> m_command;
    bool m_marksSeen = false; // once the shell sends OSC 133, its marks alone say what runs
    std::string m_cwd;
    std::string m_program;
    std::optional<Remote> m_remote; // none = this machine
    std::optional<HoverLink> m_link;
    bool m_overPill = false; // the pointer is on a context-row pill
    struct LinkProbe {
      GhosttyPointCoordinate cell;
      bool ctrl;
    };
    std::optional<LinkProbe> m_linkProbe; // the input m_link was computed from
    struct LinkScan {
      std::vector<std::u32string> texts; // viewport rows from top
      std::vector<bool> wrapped;
      int top = 0;
      int y = 0;
      int x = 0;
      std::string cwd;
      std::optional<RowLink> found; // rows relative to top
    };
    std::optional<LinkScan> m_linkScan; // linkAt's last findLink input and answer
    Settings m_settings = m_host.settings;
    themes::ThemeSpec m_theme = m_host.theme;
    void applyTerminalSettings();
    void setGridFont();
    // Moves the grid up by the part of a row the scroll offset sits in, as cellAt assumes.
    void placeGrid();
    // Hover preview of m_link: Armed waits the tooltip delay; Shown holds the content and, for an image, the
    // thumbnail it acquired (thumbPath; released when the preview leaves Shown).
    struct PreviewOff {};
    struct PreviewArmed {};
    struct PreviewShown {
      TooltipPreview content;
      std::string thumbPath;
      int thumbPx = 0;
    };
    using Preview = std::variant<PreviewOff, PreviewArmed, PreviewShown>;
    Preview m_preview;
    Timer m_previewTimer;
    Timer m_quietTimer; // one shot at the running command's quiet deadline
    std::shared_ptr<void> m_thumbWake;
    Node* m_linkAnchor = nullptr; // the tooltip anchor over the link span
    void setPreview(Preview next);
    void showPreview();
    [[nodiscard]] int previewPx() const;
    TextInputService* m_textInput = nullptr;
    std::string m_preedit;
    GhosttyPointCoordinate m_cursorCell{}; // viewport cell the IME candidate window follows
    std::unordered_set<std::uint32_t> m_keysDown; // evdev codes whose press went to the program
    void updateFocus();
    void updateBlink(bool wanted);
    void restartBlink();
    void updateTextBlink();
    // Settings::padding in logical px at ui_scale 1, added to each built-in grid inset.
    [[nodiscard]] float padding() const noexcept { return static_cast<float>(m_settings.padding); }

    bool m_windowActive = true;
    bool m_areaFocused = false;
    bool m_focused = false;
    Redraw m_redraw = Redraw::None;
    std::variant<DragIdle, DragSelecting> m_drag;

    InputArea* m_area = nullptr;
    bool m_secureInput = false;
    TerminalGridNode* m_grid = nullptr;
    std::unique_ptr<KittyImages> m_images;
    std::unique_ptr<ContextRow> m_context;
    ContextRow::Inks m_bandInks; // from the theme palette, set with the grid colours
    Renderer* m_renderer = nullptr; // the window renderer from build(); stable for the surface lifetime
    ShownTimer m_contextTick; // 1 Hz, only while a shown prompt's command runs
    std::optional<ContextKey> m_contextKey; // what the shown pills were placed for
    std::vector<std::uint16_t> m_contextRows; // viewport rows of the prompts in view at that time
    // Steady and Expired: the cursor shows and no timer runs; Expired = blinking timed out, a key restarts it.
    enum class Blink : std::uint8_t { Steady, Shown, Hidden, Expired };
    Blink m_blink = Blink::Steady;
    std::optional<TerminalCursor> m_cursor; // from the last refresh; the blink tick shows or hides it
    Timer m_blinkTimer;
    // Off: no blinking text (SGR 5) on screen and no timer. Shown, Hidden: its phase. The tick is one shot and the next
    // refresh arms it again, so a window that gets no frame ticks (hidden) stops blinking.
    enum class TextBlink : std::uint8_t { Off, Shown, Hidden };
    TextBlink m_textBlink = TextBlink::Off;
    // What a grid row shows. A row that only moved keeps what was built for it, unless it shows more than its own cells.
    struct ShownRow {
      GhosttyRenderStateRowId id{};
      std::uint32_t commandFrom = 0; // columns of the command line in it
      std::uint32_t commandTo = 0;
      bool blinks = false;  // has blinking text
      bool movable = false; // no selection, find hit, link or composed text
    };
    std::vector<ShownRow> m_shown; // per grid row
    std::vector<int> m_from;       // refresh scratch: the grid row that shows this row's cells already, or -1
    // Finds the dirty rows that only moved and moves their grid rows; false: none did.
    bool moveShownRows(std::span<const CommandSpan> commands);
    Timer m_textBlinkTimer;
    std::chrono::steady_clock::time_point m_blinkSince; // the last key or focus gain
    std::array<std::uint16_t, 2> m_cellPx{}; // cell size the terminal last got, device px
    Scrollbar* m_scrollbar = nullptr;
    GhosttyTerminalScrollbar m_scrollState{}; // rows; the bar is updated only when this changes
    float m_uiScale = 1.0F;
    float m_deviceScale = 1.0F; // buffer px per logical px the atlas was loaded for
    float m_pendingDeviceScale = 1.0F;
    float m_width = 0.0F;
    float m_height = 0.0F;
    std::uint32_t m_foreground = 0;
    std::uint32_t m_faint = 0;
    std::uint32_t m_background = 0;
    std::uint32_t m_selection = 0;
    std::uint32_t m_cursorColor = 0; // the theme accent; a program's OSC 12 colour wins
    Color m_findHit{};
    Color m_findHitCurrent{};
    struct FindClosed {};
    std::variant<FindClosed, TerminalFind> m_find; // destroyed under the terminal lock
    static constexpr std::chrono::milliseconds kDragScrollTick{16};
    Timer m_dragScroll; // repeats while a selection drag holds the pointer past the top or bottom edge
    float m_dragScrollRows = 0.0F; // fraction of a row owed to the next tick
    Timer m_findRescan; // one shot: the frame that rescans a changed screen for a regex or case-sensitive query
    static constexpr std::chrono::milliseconds kFindRescan{250};
    bool m_marksDirty = false;
    using CommandMarksKey = std::pair<std::size_t, std::optional<std::uint32_t>>; // entries, oldest prompt row
    CommandMarksKey m_commandMarksKey;
    Node* m_findLayer = nullptr; // moves with the grid origin
    RectNode* m_findRing = nullptr;
    RectNode* m_bellFlash = nullptr; // the bell line along the title band's bottom edge
    // A grid child above the text, so the grid keeps its rows: "Sized for phone" while a viewer holds the pty size,
    // "Stopped: out of memory" once systemd-oomd killed the session's programs.
    Node* m_pill = nullptr;
    std::optional<PtySession::ViewerGrid> m_pillGrid; // the viewer size m_pill shows
    bool m_pillStopped = false;                       // m_pill shows the memory stop
    void syncPill();
    void placePill();
    AnimationManager::Id m_bellAnim = 0;
    std::chrono::steady_clock::time_point m_lastBell;
    void updateMarks();
    std::vector<TerminalCell> m_rowBuffer;
    bool m_exitReported = false;
  };

} // namespace term
