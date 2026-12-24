#pragma once

#include "auth/biometric_activity.h"
#include "protocols/glass_role.h"
#include "render/animation/animation_manager.h"
#include "render/core/glass_shape.h"
#include "shell/auth/analog_clock.h"
#include "shell/auth/auth_layout.h"
#include "shell/auth/flip_clock.h"
#include "shell/auth/greeting_line.h"
#include "shell/auth/logo_mark.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

class Glyph;
class Label;
class Node;
class RectNode;
class Renderer;

// The Andromeda auth area (rulebook 9.15): avatar, name, password capsule, hint and owner message, plus the
// lock-from-phone reason card, for the lock screen and the greeter. The host keeps the real password field (invisible)
// and the auth state; this class only draws. The column never moves between states; only the capsule and the hint
// change.
class Image;

// The account picture of `login`: AccountsService's copy (GNOME and KDE settings write it, every user may read it),
// else `home`/.face when `home` is set; empty = none.
[[nodiscard]] std::string accountPicturePath(const std::string& login, const std::string& home = {});

class AuthColumn {
public:
  // Methods: the unlock glyphs of the ways in that are set up (State::face, State::fingerprint).
  enum class Trailing { None, Methods, Go, Checking };

  // One unlock glyph at the capsule's end (rulebook 9.15).
  struct Method {
    bool shown = false;
    // Active: face scans with a sweeping line, fingerprint reads with the ridges lighting from the bottom up.
    BiometricActivity activity = BiometricActivity::Idle;
    // Goes up once per miss: each new count flashes the glyph red.
    std::uint32_t misses = 0;
    bool operator==(const Method&) const = default;
  };

  // Status island (rulebook 9.15, top right): battery, network, keyboard layout.
  struct Status {
    std::string batteryGlyph;
    std::string batteryText;
    // The low-battery warning ("Battery low · 8%"), drawn in red in place of batteryText; empty = no warning.
    std::string batteryLow;
    std::string networkGlyph;
    std::string layoutLabel;
    // Lock screen charging chip ("Charging · full in 1 h 20 min"); empty while not charging. The island ignores it.
    std::string chargingText;
    bool operator==(const Status&) const = default;
  };

  // Greeter user row entry.
  struct Account {
    std::string name;
    std::string avatarPath;
    bool operator==(const Account&) const = default;
  };

  struct State {
    std::string user;
    // Greeter: two or more accounts show as a row in place of the avatar and name; the lock screen leaves it empty.
    std::vector<Account> accounts;
    std::size_t selectedAccount = 0;
    // The account picture (accountPicturePath); empty = the initial on the gradient.
    std::string avatarPath;
    std::size_t passwordLength = 0;
    std::string placeholder;
    // No greetd connection: the capsule dims to 60 %.
    bool inputOff = false;
    Trailing trailing = Trailing::None;
    // Shown side by side (face, then fingerprint) while trailing is Methods.
    Method face;
    Method fingerprint;
    std::string hint;
    bool hintError = false;
    std::string ownerMessage;
    // Empty = no reason card.
    std::string reasonTitle;
    std::string reasonBody;
    // Centered layout clock (rulebook 9.15): hero time, title-3 date 8 above it.
    std::string time;
    // Clock style (clock_style.h): one entry per line; empty = `time` on one line in the hero font.
    std::vector<std::string> clockLines;
    std::string clockFamily;
    int clockWeight = 300;
    // Letter spacing in em (the wide style).
    float clockTracking = 0.0F;
    // Outline width in em (the outline style); 0 = filled.
    float clockStroke = 0.0F;
    // Extra font axes ("wdth=75").
    std::string clockVariations;
    // Gradient ink, packed 0xRRGGBBAA; both 0 = solid label color.
    std::uint32_t clockGradientFrom = 0;
    std::uint32_t clockGradientTo = 0;
    // Analog style: draw the dial at this time instead of the text lines; hour < 0 = text clock.
    int analogHour = -1;
    int analogMinute = 0;
    // Flip style: the first line's "hh:mm" on two cards.
    bool flip = false;
    // Live style: small seconds after the first line (mockup: 20 px at a 64 px clock, label_2); empty = none.
    std::string liveSeconds;
    // Two-tone: the part after the first ':' in accent_text.
    bool clockTwoTone = false;
    // Clock ink (lockscreen.clock_color), packed 0xRRGGBBAA; 0 = label_1.
    std::uint32_t clockInk = 0;
    // Tint material: the ink at 55 %, so the wallpaper shows through the digits.
    bool clockTint = false;
    // Vertical scale of the lines; 1 = none.
    float clockStretch = 1.0F;
    // Morph: a new minute unfolds (scale + fade) instead of switching.
    bool clockMorph = false;
    // Typewriter: the caret shows this second.
    bool clockCaret = false;
    bool clockNeon = false;
    // Split: the minutes after the first ':' as outlines.
    bool clockSplit = false;
    // 7-segment: unlit segments under each line.
    bool clockGhost = false;
    // Word grid: the lit rows (clockWordGridLit); empty = no grid. Orbit: the dial draws the orbit style.
    std::vector<std::string> wordGridLit;
    bool orbit = false;
    // Glass material: the compositor draws the digits as glass (clockGlassMask); where it does not, they show as ink.
    bool clockGlass = false;
    // Live and breathing styles: the weight or width follows the seconds.
    bool clockBreathes = false;
    std::string date;
    // Greeting under the clock (greeting_style.h); empty text = none. A new greetingPlay plays it once from the start;
    // greetingMotion off shows it at rest instead.
    std::string greetingText;
    std::string greetingFamily;
    int greetingWeight = 400;
    // Text size at scale 1.
    float greetingSize = 56.0F;
    // The face of the Devanagari part; an empty family = the text has none.
    GreetingLine::Devanagari greetingDevanagari;
    GreetingAnimation greetingAnimation = GreetingAnimation::Write;
    bool greetingFade = false;
    std::uint32_t greetingPlay = 0;
    bool greetingMotion = true;
    // A play is on its way: the greeting stays hidden until greetingPlay moves.
    bool greetingWaiting = false;
    // The Andromeda logo above the clock (logo_mark.h). A new logoPlay plays it once from the start, with logoPeeks the
    // login screen's longer version; logoMotion off fades it in instead. logoWaiting hides it until logoPlay moves.
    bool logo = false;
    std::uint32_t logoPlay = 0;
    bool logoPeeks = false;
    bool logoMotion = true;
    bool logoWaiting = false;
    // Glance layout: the line 72 above the bottom while the auth sheet is closed.
    std::string glanceHint;
    Status status;

    bool operator==(const State&) const = default;
  };

  using Rect = AuthRect;

  void build(Node& root, AnimationManager& animations);
  void setState(State state);
  // Centered layout; scale = accessibility.ui_scale.
  void layout(Renderer& renderer, float sw, float sh, float scale);
  // place = placeAuth() for the same sw, sh and scale.
  void layout(Renderer& renderer, const AuthPlacement& place, float sw, float scale);
  // The visible clock lines. Empty unless the state asks for glass and a clock line shows (after layout()).
  [[nodiscard]] GlassCoverage clockGlassMask(Renderer& renderer) const;
  // clockGlassMask with each digit place showing 0, then 1 … 9, in the same box; empty for a time written in words.
  [[nodiscard]] std::vector<GlassCoverage> clockGlassFaces(Renderer& renderer) const;
  // Names the clock's look and place, whatever time it shows.
  [[nodiscard]] std::string clockPlace() const;
  // The compositor draws the clock lines as glass, so their ink hides: the glass would blur it into its own colours.
  void setClockGlassDrawn(bool drawn);
  // The ink the compositor names for text beside the glass (DskSurfaceClient::setOnGlassMaskInk): the date takes it.
  void setClockGlassInk(glass::Ink ink, bool animate);
  // A key press or touch: a playing greeting jumps to its end, and a playing logo eases into the finished one.
  void finishIntro();
  // Wrong password: the capsule shakes 3 x 8 px on the snap spring.
  void playRejected();
  // Login accepted: the column (and `alongside`, the chrome) Return on the close spring (scale 0.92, fade); reduced
  // motion fades only. `done` runs once it settled.
  void playAccepted(Node* alongside, std::function<void()> done);
  // The user is unlocking. Glance: the auth sheet Grows from the centre (open spring) or Returns (close spring); the
  // layouts that always show the column only move unlockShown(). instant = no motion.
  void setUnlocking(bool unlocking, bool instant = false);
  [[nodiscard]] bool unlocking() const noexcept { return m_unlocking; }
  // How far the unlock state shows, 0 to 1, along the sheet's motion; reduced motion: 0 or 1.
  [[nodiscard]] float unlockShown() const noexcept;
  // Runs when unlockShown() may have changed.
  void setOnUnlockShown(std::function<void()> callback) { m_onUnlockShown = std::move(callback); }
  // The opacity of the clock's glass: it recedes with the glance layer.
  [[nodiscard]] float clockGlassOpacity() const noexcept;
  // What the state shows, for the wallpaper's dim (authBackdropDim); ask after the clock glass is synced.
  [[nodiscard]] AuthDimSlots dimSlots(float scale) const;

  [[nodiscard]] Rect capsule() const noexcept { return m_capsuleRect; }
  // The password field as drawn.
  [[nodiscard]] bool capsuleHit(float sceneX, float sceneY) const;
  // The face glyph at the capsule's end is a button: a tap starts face unlock (it never starts on its own).
  [[nodiscard]] bool faceHit(float sceneX, float sceneY) const;
  // The user row entry under the scene point; -1 = none.
  [[nodiscard]] int accountAt(float sceneX, float sceneY) const;
  // The last layout() drew the user row.
  [[nodiscard]] bool accountRowShown() const;
  // The layer that recedes to 40 % while the Glance sheet is open; host cards attach here.
  [[nodiscard]] Node& glanceLayer() noexcept { return *m_glanceGroup; }
  // Avatar, name and capsule (the lock screen editor dims it).
  [[nodiscard]] Node& columnLayer() noexcept { return *m_columnGroup; }

private:
  // The mask with the lines' own text, or with every digit of them drawn as `digit` (not 0); in `box` when given.
  [[nodiscard]] GlassCoverage drawClockMask(Renderer& renderer, char digit, const GlassCoverage* box) const;
  void applySheet();
  void notifyUnlockShown() const;

  std::function<void()> m_onUnlockShown;
  AnimationManager* m_animations = nullptr;
  State m_state;
  AuthPlacement m_place;
  bool m_unlocking = false;
  bool m_accepted = false;
  // 0 = sheet closed, 1 = open.
  float m_sheetT = 0.0F;
  AnimationManager::Id m_sheetAnim = 0;
  Node* m_group = nullptr;
  // Clock, date and glance hint: recede to 40 % while the Glance sheet is open.
  Node* m_glanceGroup = nullptr;
  Label* m_glanceHint = nullptr;
  // Sheet, reason card and account column: fade in with the sheet in Glance.
  Node* m_columnGroup = nullptr;
  RectNode* m_sheet = nullptr;
  RectNode* m_avatar = nullptr;
  Image* m_avatarImage = nullptr;
  // The picture m_avatarImage holds; empty = none loaded.
  std::string m_avatarShown;
  Label* m_initial = nullptr;
  Label* m_name = nullptr;
  struct AccountItem {
    RectNode* fill = nullptr;
    RectNode* avatar = nullptr;
    Image* image = nullptr;
    std::string shown;
    Label* initial = nullptr;
    Label* name = nullptr;
  };
  std::vector<AccountItem> m_accounts;
  void layoutAccounts(Renderer& renderer, float cx, float bottom, float s, bool visible);
  Node* m_capsuleGroup = nullptr;
  RectNode* m_capsule = nullptr;
  Label* m_field = nullptr;
  RectNode* m_go = nullptr;
  Glyph* m_goGlyph = nullptr;
  // The face (0) and fingerprint (1) glyphs.
  struct MethodGlyph {
    // The 24 px slot: the face slot is also the tap target.
    Node* slot = nullptr;
    Glyph* base = nullptr;
    // The glyph's box, clipping the effect: face's scan line, or fingerprint's accent copy that the read reveals.
    Node* clip = nullptr;
    Glyph* overlay = nullptr;
    RectNode* line = nullptr;
    float boxX = 0.0F;
    float boxY = 0.0F;
    float boxW = 0.0F;
    float boxH = 0.0F;
    float scale = 1.0F;
    BiometricActivity activity = BiometricActivity::Idle;
    std::uint32_t misses = 0;
    bool seen = false;
    bool visible = false;
    // The way in was set up at the last layout: the fingerprint greets once when it becomes available, not each time
    // the field empties.
    bool setUp = false;
    // The miss flash holds 1.5 s.
    bool missing = false;
    AnimationManager::Id loop = 0;
    AnimationManager::Id hold = 0;
    AnimationManager::Id nudge = 0;
  };
  std::array<MethodGlyph, 2> m_methods{};
  void layoutMethods(Renderer& renderer, float goX, float capH, float s);
  void applyMethodLook(std::size_t index);
  void startMethodLoop(std::size_t index, bool once);
  void stopMethodLoop(std::size_t index);
  void flashMethodMiss(std::size_t index);
  Label* m_hint = nullptr;
  Label* m_owner = nullptr;
  RectNode* m_card = nullptr;
  Glyph* m_cardGlyph = nullptr;
  Label* m_cardTitle = nullptr;
  Label* m_cardBody = nullptr;
  RectNode* m_island = nullptr;
  Glyph* m_batteryGlyph = nullptr;
  Label* m_batteryText = nullptr;
  Glyph* m_networkGlyph = nullptr;
  Label* m_layoutText = nullptr;
  Label* m_date = nullptr;
  void moveDateTone(bool animate);
  void applyDateInk();
  bool m_clockGlassDrawn = false;
  glass::Ink m_clockGlassInk = glass::Ink::White;
  // 0 white to 1 dark ink.
  float m_dateTone = 0.0F;
  AnimationManager::Id m_dateAnim = 0;
  // Clock lines (stacked and word styles use up to three); the accent label holds the two-tone minutes.
  std::array<Label*, 3> m_clockLines{};
  // Neon: a wide faint outline under each line.
  std::array<Label*, 3> m_clockGlow{};
  // Word grid: dim letters, then the lit letters on top (one label per row each).
  std::array<Label*, 10> m_gridDim{};
  std::array<Label*, 10> m_gridLit{};
  Label* m_caret = nullptr;
  // Morph: the line text last laid out; a change unfolds the new text.
  std::string m_morphText;
  AnimationManager::Id m_morphAnim = 0;
  Label* m_clockAccent = nullptr;
  Label* m_clockSeconds = nullptr;
  AnalogClock m_analog;
  FlipClock m_flip;
  GreetingLine m_greeting;
  // The greetingPlay last started.
  std::uint32_t m_greetingPlayed = 0;
  LogoMark m_logo;
  std::uint32_t m_logoPlayed = 0;
  // The greeting's play waits for its turn in the logo's.
  bool m_greetingAfterLogo = false;
  Rect m_capsuleRect;
  float m_shakeAmplitude = 8.0F;
};
