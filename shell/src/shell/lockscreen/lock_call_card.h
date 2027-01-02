#pragma once

#include "shell/auth/auth_layout.h"

#include <cstdint>
#include <string>

class Glyph;
class Label;
class Node;
class RectNode;
class Renderer;

// Rulebook 9.15 call card: a ringing call on the lock screen, on a phone or in an app of this computer. Thick glass, w 400, r 24, p 16; avatar 48 on
// fill_2, "Incoming call" + the device (the caller only when notification content is shown); "Decline" (danger, lock
// symbol: it asks for the password first) and "Answer on phone" (success; the phone answers, the desktop cannot).
// A call in an app has "Answer" there with the lock symbol too: it is answered once the password is typed.
class LockCallCard {
public:
  struct State {
    // Empty = no ringing call.
    std::string deviceId;
    // The app call that rings, where there is no device; 0 = none.
    std::uint32_t appCall = 0;
    std::string title;
    std::string detail;
    // The app lets its call be declined; a phone always does.
    bool declines = true;
    // The user pressed Decline: the hint asks for the password; the call is declined after unlock.
    bool declinePending = false;
    // The same for Answer.
    bool answerPending = false;
    [[nodiscard]] bool rings() const noexcept { return !deviceId.empty() || appCall != 0; }
    bool operator==(const State&) const = default;
  };

  void build(Node& parent);
  void setState(State state);
  [[nodiscard]] const State& state() const noexcept { return m_state; }
  // `bottom` = the y the card ends at (32 above the account column); centred on `cx`.
  void layout(Renderer& renderer, float cx, float bottom, float scale);
  [[nodiscard]] bool declineHit(float x, float y) const;
  // Only for a call in an app.
  [[nodiscard]] bool answerHit(float x, float y) const;

  // Card height at scale 1 with the 32 gap above the account column (for AuthPlacementInput).
  static constexpr float kBlockHeight = 32.0F + 16.0F + 48.0F + 16.0F + 40.0F + 16.0F;

private:
  State m_state;
  Node* m_group = nullptr;
  RectNode* m_bg = nullptr;
  RectNode* m_avatar = nullptr;
  Glyph* m_avatarGlyph = nullptr;
  Label* m_title = nullptr;
  Label* m_detail = nullptr;
  RectNode* m_decline = nullptr;
  Glyph* m_declineGlyph = nullptr;
  Label* m_declineLabel = nullptr;
  RectNode* m_answer = nullptr;
  Glyph* m_answerGlyph = nullptr;
  Label* m_answerLabel = nullptr;
  AuthRect m_declineRect;
  AuthRect m_answerRect;
};
