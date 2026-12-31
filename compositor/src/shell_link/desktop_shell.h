#pragma once

#include "assist/dictation.h"
#include "chrome/hover_click.h"
#include "policy/desktop_shell_part.h"
#include "protocols/action_trail.h"
#include "settings/key_assist.h"
#include "shell_link/action_grants.h"
#include "shell_link/utility_shortcut.h"
#include "util/tracked.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <unordered_map>
#include <utility>
#include <vector>

struct dsk_shell_v1_interface;
struct wl_client;
struct wl_global;
struct wl_resource;

namespace andromeda {

  class AreaScroller;
  class ClipboardGate;
  class Output;
  class SeatPart;
  struct PolicyContext;
  class View;
  class Workspace;
  enum class KeybindSource : uint8_t;

  // Serves dsk_shell_v1: keybind actions, lock-key state, and system bells for the desktop shell.
  class DesktopShell final : public DesktopShellPart {
  public:
    explicit DesktopShell(const PolicyContext& context);
    ~DesktopShell();

    DesktopShell(const DesktopShell&) = delete;
    DesktopShell& operator=(const DesktopShell&) = delete;

    bool sendDragLocation(uint32_t id, const char* output, bool right, uint32_t kinds, wl_client* source);
    void sendDragEnded(uint32_t id, bool dropped, bool alt, wl_client* source);
    // False when no shell is bound. An Input command reaches a version 8 shell as user_action with a fresh grant.
    bool sendAction(std::string_view command, KeybindSource source);
    // Asks the shell for the menu of `view` at a layout point. False when no shell is bound or the window has no menu:
    // a sheet belongs to its parent.
    bool showWindowMenu(const View& view, double lx, double ly);
    void cancelUtilityShortcut();
    // False when no bound shell speaks version 2.
    bool sendBell(std::string_view appId);
    void setLockKeys(bool capsLock, bool numLock, bool scrollLock);
    // latched and locked are accessibility_modifier bits.
    void setAccessibility(const KeyAssistSettings& settings, uint32_t latched, uint32_t locked);
    // A key gesture turned a feature on or off.
    void sendAccessibilityToggled(AssistFeature feature, bool enabled);
    void setHoverClick(bool enabled, HoverChoice choice, bool sticky, bool paused) override;
    void setZoomFollow(bool caret, bool focus) override;
    void setDictationState(DictationState state) override;
    void insertText(std::string_view text) override;
    // Where the pointer rests: the client under it, in its window geometry and in output coordinates.
    struct LargeTextSpot {
      uint32_t pid = 0;
      std::string title;
      int x = 0;
      int y = 0;
      std::string output;
      int outputX = 0;
      int outputY = 0;
    };
    void sendLargeText(uint32_t serial, const LargeTextSpot& spot);
    void sendLargeTextEnd();
    void setTextInputState(bool enabled, uint32_t purpose, uint32_t hint, int x, int y, int width, int height) override;
    void sendTextInputTapped() override;
    // Both reach only shells that bound version 3. sendRecovered does nothing unless sendRelock came before it.
    void sendRelock();
    // The previous compositor crashed: the next shell to bind gets `restarted` once.
    void setRestarted() { m_restartPending = true; }
    void sendRecovered();
    // Releases the keys the shell pressed with dsk_shell_v1 key and has not released.
    void releaseKeys();
    // The flags the shell last reported for the app process, from dsk_shell_v1 app_activity.
    [[nodiscard]] std::optional<uint32_t> appActivity(uint32_t pid) const;
    // dsk_shell_v1 app_activity_flag bits.
    static constexpr uint32_t kActivityAudio = 1;
    static constexpr uint32_t kActivityCall = 2;
    static constexpr uint32_t kActivityUserWork = 4;
    static constexpr uint32_t kActivityTrayItem = 8;
    // Every pid with flags, as (pid, app_activity_flag bits).
    [[nodiscard]] std::vector<std::pair<uint32_t, uint32_t>> appActivities() const;
    [[nodiscard]] bool boundBy(const wl_client* client) const;
    // An output left theme capture; sends frame_frozen once no output captures.
    void outputFrozen();
    // The pid of every client bound to dsk_shell_v1 (the shell, the lock screen).
    [[nodiscard]] std::vector<pid_t> clientPids() const;
    // Ends a peek the shell left showing, as end_peek does. The overview calls it before it takes window opacity.
    void endPeek();
    // A window stopped showing (unmapped, minimized, on a hidden workspace). A peeked one leaves the peek set, and once
    // the set is empty the other windows fade back in.
    void viewHidden(const View* view);
    [[nodiscard]] AreaScroller& areaScroller() const { return *m_areaScroller; }
    [[nodiscard]] ClipboardGate& clipboardGate() const { return *m_clipboardGate; }

  private:
    // The scanner also declares a wl_interface variable of this name, so the struct needs its elaborated form.
    static const struct dsk_shell_v1_interface kImplementation;

    static void bind(wl_client* client, void* data, uint32_t version, uint32_t id);
    static void handleDestroy(wl_client* client, wl_resource* resource);
    static void handleAppActivity(wl_client* client, wl_resource* resource, uint32_t pid, uint32_t flags);
    static void handleInsertText(wl_client* client, wl_resource* resource, const char* text);
    static void handleKey(wl_client* client, wl_resource* resource, uint32_t keysym, uint32_t state);
    static void handleGetGlobalShortcutsSession(wl_client* client, wl_resource* resource, uint32_t id, const char* appId);
    static void handleSleepReady(wl_client* client, wl_resource* resource);
    static void handleFreezeFrame(wl_client* client, wl_resource* resource, uint32_t serial);
    static void handleCaptureStill(wl_client* client, wl_resource* resource, uint32_t id, uint32_t options);
    static void handleThawFrame(wl_client* client, wl_resource* resource, uint32_t serial);
    static void handleNameToken(wl_client* client, wl_resource* resource, uint32_t grant, const char* token);
    static void handleRegisterSettings(wl_client* client, wl_resource* resource, wl_resource* surface);
    static void handlePresentSettings(wl_client* client, wl_resource* resource, uint32_t serial, wl_resource* surface);
    static void handleRegisterActivity(wl_client* client, wl_resource* resource, wl_resource* surface);
    static void handlePresentActivity(wl_client* client, wl_resource* resource, uint32_t serial, wl_resource* surface);
    static void handleRegisterWallpaper(wl_client* client, wl_resource* resource, wl_resource* surface);
    static void handlePresentWallpaper(wl_client* client, wl_resource* resource, uint32_t serial, wl_resource* surface);
    static void handlePeek(wl_client* client, wl_resource* resource, const char* identifier);
    static void handleEndPeek(wl_client* client, wl_resource* resource);
    static void handleFollowTextInput(wl_client* client, wl_resource* resource, uint32_t follow);
    static void handlePickHoverClick(wl_client* client, wl_resource* resource, uint32_t choice);
    static void handleSetHoverClickPanel(wl_client* client, wl_resource* resource, wl_resource* surface);
    static void handleZoomRect(
        wl_client* client, wl_resource* resource, uint32_t source, int32_t x, int32_t y, int32_t width, int32_t height
    );
    static void handleDictateStart(wl_client* client, wl_resource* resource);
    static void handleDictatePreedit(wl_client* client, wl_resource* resource, const char* text);
    static void handleDictateCommit(wl_client* client, wl_resource* resource, const char* text);
    static void handleDictateEnd(wl_client* client, wl_resource* resource);
    static void handleLargeTextAnswer(wl_client* client, wl_resource* resource, uint32_t serial, uint32_t shown);
    static void handleSetTextInputTaps(wl_client* client, wl_resource* resource, uint32_t kinds);
    static void handleSetOnScreenKeyboard(
        wl_client* client, wl_resource* resource, wl_resource* surface, int32_t x, int32_t y, int32_t width,
        int32_t height
    );
    static void handleSetOnScreenKeyboardRoom(wl_client* client, wl_resource* resource, uint32_t around);
    static void handleGetAreaScroller(
        wl_client* client, wl_resource* resource, uint32_t id, wl_resource* output, int32_t x, int32_t y
    );
    static void handleClipboardAnswer(wl_client* client, wl_resource* resource, uint32_t serial, uint32_t allow);
    static void handleResourceDestroyed(wl_resource* resource);
    // False when no session shell can show the question, and while the session is locked.
    [[nodiscard]] bool sendClipboardBlocked(uint32_t serial, const std::string& app);
    void sendClipboardBlockedEnd(uint32_t serial);
    struct UtilityRegistration {
      wl_resource* owner = nullptr;
      Ref<View> view;
    };
    [[nodiscard]] UtilityRegistration& registration(UtilityShortcutRole role);
    static void registerUtility(UtilityShortcutRole role, wl_client* client, wl_resource* resource, wl_resource* surface);
    static void presentUtility(
        UtilityShortcutRole role, wl_client* client, wl_resource* resource, uint32_t serial, wl_resource* surface
    );
    [[nodiscard]] bool offerUtilityShortcut(UtilityShortcutRole role);
    [[nodiscard]] bool presentWallpaperApp();

    void sendLockKeys(wl_resource* resource) const;
    void sendTextInputState(wl_resource* resource) const;
    void sendAccessibilityState(wl_resource* resource) const;
    void sendHoverClickState(wl_resource* resource) const;
    void sendZoomFollow(wl_resource* resource) const;
    // Fades every window out but the peeked ones and the dialogs attached to them; with none peeked, fades all back.
    void applyPeek();

    const PolicyContext& m_context;
    std::unique_ptr<AreaScroller> m_areaScroller;
    std::unique_ptr<ClipboardGate> m_clipboardGate;
    wl_global* m_global = nullptr;
    std::vector<wl_resource*> m_resources;
    // The ones of the session's own shell; the greeter and test tools bind too.
    std::vector<wl_resource*> m_sessionShells;
    bool m_capsLock = false;
    bool m_numLock = false;
    bool m_scrollLock = false;
    struct AccessibilityState {
      uint32_t features = 0;
      uint32_t latched = 0;
      uint32_t locked = 0;
      bool operator==(const AccessibilityState&) const = default;
    } m_accessibility;
    struct HoverClickState {
      bool enabled = false;
      HoverChoice choice = HoverChoice::Left;
      bool sticky = false;
      bool paused = false;
      bool operator==(const HoverClickState&) const = default;
    } m_hoverClick;
    uint32_t m_zoomFollow = 0; // dsk_shell_v1 zoom_source bits
    wl_resource* m_dictationOwner = nullptr; // the shell that started the dictation
    bool m_relocked = false;
    bool m_restartPending = false;
    // The shell that sent the freeze_frame not yet answered; nullptr when none waits.
    wl_resource* m_freezeOwner = nullptr;
    uint32_t m_freezeSerial = 0;
    // The windows dsk_shell_v1 peek shows alone, and the shell that asked; a Ref nulls itself when its window unmaps.
    std::vector<Ref<View>> m_peeked;
    wl_resource* m_peekOwner = nullptr;
    // The shell whose on-screen keyboard is open.
    wl_resource* m_textInputFollower = nullptr;
    // The shell that asked for taps other than the default.
    wl_resource* m_tapOwner = nullptr;
    // The shell that named its on-screen keyboard's surface.
    wl_resource* m_keyboardOwner = nullptr;
    // The shell whose windows make room around it.
    wl_resource* m_keyboardRoomOwner = nullptr;
    // The shell that named the hover to click panel.
    wl_resource* m_hoverPanelOwner = nullptr;
    struct TextInputState {
      bool enabled = false;
      uint32_t purpose = 0;
      uint32_t hint = 0;
      int x = 0;
      int y = 0;
      int width = 0;
      int height = 0;
      bool operator==(const TextInputState&) const = default;
    } m_textInput;
    struct AppActivity {
      uint32_t flags;
      wl_resource* owner;
    };
    std::unordered_map<uint32_t, AppActivity> m_appActivity;
    // keysym -> evdev keycode of each key pressed and not yet released.
    std::unordered_map<uint32_t, uint32_t> m_pressedKeys;
    ActionGrants m_grants;
    trail::Repeats m_actionRepeats;
    UtilityRegistration m_settings;
    UtilityRegistration m_activity;
    UtilityRegistration m_wallpaper;
    UtilityShortcutOffer m_shortcut;
    struct Presentation {
      SeatPart* seat = nullptr;
      Ref<Workspace> source;
      Ref<Workspace> target;
      Ref<Output> output;
      uint64_t config = 0;
    } m_presentation;
  };

} // namespace andromeda
