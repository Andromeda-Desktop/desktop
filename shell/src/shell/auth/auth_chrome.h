#pragma once

#include "shell/auth/auth_layout.h"
#include "shell/auth/person_avatar.h"

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

class Glyph;
class InputArea;
class Label;
class Node;
class RectNode;
class Renderer;

// The controls around the auth column on the lock screen and the greeter (rulebook 9.15): the session button (bottom
// right) and its power menu, the on-screen keyboard button and the session chip left of it, switch user (bottom left),
// and one open menu. Switch user shows one person; "N more" beside them opens the list of the others, which scrolls past
// five rows. In the Picture layout all of it is one quiet row along the foot of the screen, with the battery and the
// network in it. Draws and hit-tests, and moves the keyboard's focus along its controls; the host owns the actions.
class AuthChrome {
public:
  enum class Menu { None, People, Session, Power };
  // Person: Hit::index in State::people, from the corner or the open list.
  // Peek: the button in the password field that shows it while held (PasswordPeek); the column draws it.
  enum class Target { None, Person, People, Session, Layout, Keyboard, Power, Item, Menu, Peek };

  struct Item {
    std::string glyph;
    std::string label;
    bool operator==(const Item&) const = default;
  };

  struct State {
    // Everyone else on this computer, most likely first; empty = no switch user.
    std::vector<AuthPerson> people;
    std::string loggedIn; // "Logged in"
    std::string more;     // "3 more"
    // Empty = no session chip (one session installed).
    std::string sessionLabel;
    // The button that opens the on-screen keyboard, and whether it is open.
    bool keyboard = false;
    bool keyboardOpen = false;
    Menu menu = Menu::None;
    std::vector<Item> items;
    int current = -1;
    // Under the pointer: the item, or in the people list the index in `people`.
    int hover = -1;
    // The Picture layout: one row along the foot of the screen.
    bool row = false;
    // In the row, what the status island shows elsewhere: the battery, the network, and the keyboard layout, whose
    // press goes to the next one.
    std::string batteryGlyph;
    std::string batteryText;
    bool batteryLow = false;
    std::string networkGlyph;
    std::string layoutLabel;
    // False on the login screen, which only says which layout it is.
    bool layoutSwitches = true;
    // What a screen reader says for the controls that show no words, and "Other people" for the row.
    std::string otherPeople;
    std::string sessionName;
    std::string layoutName;
    std::string keyboardName;
    std::string powerName;
    // Where the field has its button (AuthColumn::peekRect); empty = none.
    AuthRect peek;
    std::string peekName;
    bool operator==(const State&) const = default;
  };

  struct Hit {
    Target target = Target::None;
    int index = -1;
    bool operator==(const Hit&) const = default;
  };

  void build(Node& root);
  // Minimal lock layout: the chrome hides until the pointer moves.
  void setVisible(bool visible);
  // The whole chrome (buttons, chips, menu), for the login Return.
  [[nodiscard]] Node& layer() noexcept { return *m_group; }
  void setState(State state);
  [[nodiscard]] const State& state() const noexcept { return m_state; }
  // scale = accessibility.ui_scale.
  // keyboardTop, keyboardW: the open on-screen keyboard; where it reaches a corner, the controls sit above it.
  void layout(Renderer& renderer, float sw, float sh, float scale, float keyboardTop = 0.0F, float keyboardW = 0.0F);
  [[nodiscard]] Hit hitTest(float x, float y) const;
  // The row's control under the pointer lights up; true when that changed.
  bool pointAt(float x, float y);
  // What a key does here. Ignored: it is not for the controls, and they have no focus left. Used: the focus or the
  // highlighted item moved. Press: the host does what a press on `hit` does. Close: the open menu goes.
  enum class KeyResult : std::uint8_t { Ignored, Used, Press, Close };
  struct KeyAnswer {
    KeyResult result = KeyResult::Ignored;
    Hit hit;
  };
  // Tab and Shift+Tab walk the controls and end at the password; with one focused, the arrows move along the row or the
  // open menu, Enter and Space press, Escape closes the menu or goes back to the password, and any other key is the
  // password's.
  [[nodiscard]] KeyAnswer key(std::uint32_t sym, std::uint32_t modifiers);
  // The row comes and goes with the password field: 0..1. Under a half nothing can be pressed.
  void setShown(float shown);
  void dropFocus();
  // The control with the keyboard's focus; null = the password has it.
  [[nodiscard]] InputArea* focusedArea() const;
  // The first index of the open list of people.
  [[nodiscard]] int firstPerson() const noexcept { return static_cast<int>(listFirst()); }
  // Runs what a press on a control does, for assistive technology.
  void setOnActivate(std::function<void(Hit)> callback) { m_onActivate = std::move(callback); }
  // Scrolls the open people list under the pointer; false when it did not take the wheel.
  bool scroll(float x, float y, float delta);

private:
  using Rect = AuthRect;

  struct Chip {
    RectNode* bg = nullptr;
    Glyph* glyph = nullptr;
    Label* label = nullptr;
    Rect rect;
  };

  struct Row {
    RectNode* bg = nullptr;
    Glyph* glyph = nullptr;
    Label* label = nullptr;
  };

  struct PersonRow {
    RectNode* bg = nullptr;
    PersonAvatar avatar;
    Label* name = nullptr;
    Label* state = nullptr;
    Rect rect;
  };

  void layoutChip(Renderer& renderer, Chip& chip, float x, float y, bool alignRight, float s);
  void layoutMenu(Renderer& renderer, float s);
  void layoutPeople(Renderer& renderer, float bottom, float s);
  void layoutPeopleList(Renderer& renderer, float s);
  void layoutBar(Renderer& renderer, float sw, float sh, float s, float keyboardTop, float keyboardW);
  void layoutFoot(Renderer& renderer, float sw, float y, float s);
  void layoutControls(float s);
  // The controls that show, in the order of the focus.
  [[nodiscard]] std::vector<Hit> controls() const;
  [[nodiscard]] Rect rectOf(const Hit& control) const;
  // The first person of the open list: the row's pill stands for all of them.
  [[nodiscard]] std::size_t listFirst() const noexcept { return m_state.row ? 0 : 1; }
  [[nodiscard]] int itemCount() const;
  void layoutPersonRow(Renderer& renderer, PersonRow& row, const AuthPerson& person, const Rect& rect, float s);

  State m_state;
  Node* m_group = nullptr;
  Chip m_session;
  Chip m_power;
  Chip m_keyboard;
  Chip m_layout;
  // The row's battery and network, which take no press.
  Glyph* m_battery = nullptr;
  Label* m_batteryText = nullptr;
  Glyph* m_network = nullptr;
  // Up to three faces for the row's people.
  std::array<PersonAvatar, 3> m_faces;
  std::array<RectNode*, 3> m_faceRims{};
  // One per control, where it stands: what a screen reader reads and focuses.
  std::array<InputArea*, 7> m_areas{};
  RectNode* m_ring = nullptr;
  float m_shown = 1.0F;
  std::optional<Hit> m_focus;
  std::optional<Hit> m_under;
  std::function<void(Hit)> m_onActivate;
  RectNode* m_menuBg = nullptr;
  std::vector<Row> m_rows;
  Rect m_menuRect;
  std::vector<Rect> m_rowRects;
  RectNode* m_pill = nullptr;
  PersonRow m_first;
  RectNode* m_moreBg = nullptr;
  Label* m_more = nullptr;
  Glyph* m_moreGlyph = nullptr;
  Rect m_pillRect;
  Rect m_moreRect;
  // The rows' clip, over m_menuBg.
  Node* m_list = nullptr;
  std::vector<PersonRow> m_people;
  RectNode* m_thumb = nullptr;
  float m_scroll = 0.0F;
  float m_scrollMax = 0.0F;
  int m_shownHover = -1;
};
