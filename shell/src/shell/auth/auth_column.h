#pragma once

#include "auth/biometric_activity.h"
#include "render/animation/animation_manager.h"
#include "shell/auth/auth_layout.h"
#include "shell/auth/clock_view.h"
#include "shell/auth/cut_ink.h"
#include "shell/auth/greeting_line.h"
#include "shell/auth/lock_eye.h"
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

class AuthColumn final : public GlassClock {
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

  struct State : ClockState {
    std::string user;
    // The user name, for the colour of an avatar without a picture.
    std::string login;
    // The account picture (accountPicturePath); empty = the initial on the user's colour.
    std::string avatarPath;
    std::size_t passwordLength = 0;
    // The field has the button that shows the password, while something is typed.
    bool peek = false;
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
    std::string reasonGlyph = "device-mobile";
    std::string reasonTitle;
    std::string reasonBody;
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
    // The logo's eye without the logo (lock_eye.h): the lock screen's. A new eyeArrivals: the lock screen came up, or
    // the computer woke on it. eyeIdle: it may peek on its own.
    bool eye = false;
    bool eyeIdle = true;
    std::uint32_t eyeArrivals = 0;
    // Glance layout: the line 72 above the bottom while the auth sheet is closed.
    std::string glanceHint;
    Status status;

    bool operator==(const State&) const = default;
  };

  using Rect = AuthRect;

  // The clock and date go into `clockRoot`, under everything else, where there is one: they can then stay while `root`
  // fades.
  void build(Node& root, AnimationManager& animations, Node* clockRoot = nullptr);
  void setState(State state);
  // Centered layout; scale = accessibility.ui_scale.
  void layout(Renderer& renderer, float sw, float sh, float scale);
  // place = placeAuth() for the same sw, sh and scale.
  // `shown`: the password in plain letters while its button is held (PasswordPeek); no part of the state, so nothing
  // keeps it but the field that draws it.
  void layout(
      Renderer& renderer, const AuthPlacement& place, float sw, float scale, std::string_view shown = {}
  );
  // Where the digits lie, after layout(); empty for a clock without digits.
  [[nodiscard]] AuthRect digitsBounds(Renderer& renderer) const { return m_clock.digitsBounds(renderer); }
  // The clock with its date, a dial or words too; empty while it does not show.
  [[nodiscard]] AuthRect clockArea(Renderer& renderer) const;
  // What of it is drawn here: the date alone while the compositor draws the digits.
  [[nodiscard]] AuthRect clockInkArea(Renderer& renderer) const;
  // GlassClock, after layout(). No mask where an open sheet reaches the clock.
  [[nodiscard]] GlassCoverage clockGlassMask(Renderer& renderer) const override;
  void setClockGlassDrawn(bool drawn) override;
  void setClockGlassInk(glass::Ink ink, bool animate) override;
  // Tinted and solid digits that something may stand in front of: their coverage, like clockGlassMask(), which is empty
  // for them. Empty for glass and for a style that is more than its digits' ink (neon, two inks).
  [[nodiscard]] GlassCoverage clockInkMask(Renderer& renderer) const;
  // What stands in front of `mask` = clockInkMask(), its size; empty: nothing.
  void setClockInkFront(Renderer& renderer, const GlassCoverage& mask, std::vector<std::uint8_t> front);
  // The picture behind is drawn blurred: such digits come out whole in front of it, and go back.
  void setClockInkWhole(bool whole);
  // Frees the textures of such digits, with their context current: before the scene goes.
  void dropClockInk();
  // A key press or touch: a playing greeting jumps to its end, and a playing logo eases into the finished one.
  void finishIntro();
  // The lock screen's eye (State::eye): the host tells it of the pointer and the unlock.
  [[nodiscard]] LockEye& eye() noexcept { return m_eye; }
  // Wrong password: the capsule shakes 3 x 8 px on the snap spring, and the eye its head.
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
  [[nodiscard]] float clockGlassOpacity() const noexcept override;
  [[nodiscard]] float clockGlassFrost() const noexcept override { return m_state.clockFrost; }
  // The clock and date are hidden until they can show as they stay, then fade in: the picture's part in front of them
  // is still being cut.
  void setClockWaiting(bool waiting);
  // How far the clock and date have faded for something that takes their place, 0 to 1.
  void setClockGone(float gone);
  // Where layout() put the clock.
  [[nodiscard]] const ClockPlacement& clockPlacement() const noexcept { return m_clockPlace; }
  // What the state shows, for the wallpaper's dim (authBackdropDim); ask after the clock glass is synced.
  [[nodiscard]] AuthDimSlots dimSlots(float scale) const;

  [[nodiscard]] Rect capsule() const noexcept { return m_capsuleRect; }
  // The field's shape, for the glass behind it (AuthBackdrop); null until built.
  [[nodiscard]] const Node* field() const noexcept;
  // The compositor draws glass behind the field, so it has no fill of its own from the next layout().
  void setFieldGlass(bool glass) noexcept { m_fieldGlass = glass; }
  // The password field as drawn.
  [[nodiscard]] bool capsuleHit(float sceneX, float sceneY) const;
  // The face glyph at the capsule's end is a button: a tap starts face unlock (it never starts on its own).
  [[nodiscard]] bool faceHit(float sceneX, float sceneY) const;
  // The button in the field that shows the password while it is held; empty = none.
  [[nodiscard]] const Rect& peekRect() const noexcept { return m_peekRect; }
  // The layer that recedes to 40 % while the Glance sheet is open.
  [[nodiscard]] Node& glanceLayer() noexcept { return *m_glanceGroup; }
  // In it, what makes room for the column where that rests (AuthPlacement::columnRests); host cards attach here.
  [[nodiscard]] Node& restLayer() noexcept { return *m_restGroup; }
  // A card over the clock's place, as a ringing call: the digits under it are no glass, which would be drawn over it.
  void setCardOver(const AuthRect& card) noexcept { m_cardOver = card; }
  // Glass there would be drawn over the password: what it is made of is ink under it instead.
  [[nodiscard]] bool meetsAccount(const GlassCoverage& glass) const noexcept;
  // Avatar, name and capsule (the lock screen editor dims it).
  [[nodiscard]] Node& columnLayer() noexcept { return *m_columnGroup; }

private:
  // The open sheet or a card, which the clock's glass must not cover; null = nothing does.
  [[nodiscard]] const AuthRect* covering() const noexcept;
  [[nodiscard]] bool clockShows() const;
  void applySheet();
  void applyRest();
  void applyClock();
  void notifyUnlockShown() const;

  std::function<void()> m_onUnlockShown;
  AnimationManager* m_animations = nullptr;
  State m_state;
  AuthPlacement m_place;
  float m_scale = 1.0F;
  bool m_unlocking = false;
  bool m_accepted = false;
  // 0 = sheet closed, 1 = open.
  float m_sheetT = 0.0F;
  AnimationManager::Id m_sheetAnim = 0;
  Node* m_group = nullptr;
  // Clock, date and glance hint: recede to 40 % while the Glance sheet is open.
  Node* m_glanceGroup = nullptr;
  Node* m_restGroup = nullptr;
  Node* m_clockGroup = nullptr;
  bool m_clockApart = false; // in a parent of its own
  float m_clockReady = 1.0F;
  float m_clockGone = 0.0F;
  bool m_clockOverField = false;
  bool m_fieldGlass = false;
  bool m_clockWaiting = false;
  AnimationManager::Id m_clockAnim = 0;
  AuthRect m_cardOver;
  // The shade behind a column that rests.
  RectNode* m_foot = nullptr;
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
  Node* m_capsuleGroup = nullptr;
  RectNode* m_capsule = nullptr;
  Label* m_field = nullptr;
  RectNode* m_go = nullptr;
  Glyph* m_goGlyph = nullptr;
  Glyph* m_peekGlyph = nullptr;
  Rect m_peekRect;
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
  ClockView m_clock;
  bool m_glassDrawn = false;
  // Ink with what stands in front cut out of it, and what it was drawn from.
  struct InkDrawn {
    GlassCoverage mask;
    std::vector<std::uint8_t> front;
    CutInk::Ink ink;
    bool operator==(const InkDrawn&) const = default;
  };
  CutInk m_cutInk;
  InkDrawn m_inkDrawn;
  ClockPlacement m_clockPlace;
  GreetingLine m_greeting;
  // The greetingPlay last started.
  std::uint32_t m_greetingPlayed = 0;
  LogoMark m_logo;
  std::uint32_t m_logoPlayed = 0;
  LockEye m_eye;
  // The greeting's play waits for its turn in the logo's.
  bool m_greetingAfterLogo = false;
  Rect m_capsuleRect;
  float m_shakeAmplitude = 8.0F;
};
