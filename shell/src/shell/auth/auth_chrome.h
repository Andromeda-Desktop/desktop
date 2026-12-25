#pragma once

#include "shell/auth/auth_layout.h"
#include "shell/auth/person_avatar.h"

#include <string>
#include <vector>

class Glyph;
class Label;
class Node;
class RectNode;
class Renderer;

// The controls around the auth column on the lock screen and the greeter (rulebook 9.15): the session button (bottom
// right) and its power menu, the on-screen keyboard button and the session chip left of it, switch user (bottom left),
// and one open menu. Switch user shows one person; "N more" beside them opens the list of the others, which scrolls past
// five rows. Draws and hit-tests only; the host owns the actions.
class AuthChrome {
public:
  enum class Menu { None, People, Session, Power };
  // Person: Hit::index in State::people, from the corner or the open list.
  enum class Target { None, Person, People, Session, Power, Keyboard, Item, Menu };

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
    bool operator==(const State&) const = default;
  };

  struct Hit {
    Target target = Target::None;
    int index = -1;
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
  void layoutPersonRow(Renderer& renderer, PersonRow& row, const AuthPerson& person, const Rect& rect, float s);

  State m_state;
  Node* m_group = nullptr;
  Chip m_session;
  Chip m_power;
  Chip m_keyboard;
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
};
