#pragma once

#include "render/core/color.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

class Image;
class Label;
class Node;
class PeopleService;
class RectNode;
class Renderer;

// One of the computer's users as switch user, the lock screen and the login screen show them.
struct AuthPerson {
  std::string login;
  std::string name;
  std::string picture; // accountPicturePath(); empty = the initial on the person's colour
  bool loggedIn = false;
  bool operator==(const AuthPerson&) const = default;
};

// The other people of this computer with their pictures; empty without the service.
[[nodiscard]] std::vector<AuthPerson> authPeople(const PeopleService* people);
// The flat colour of an avatar without a picture: the same account has the same colour everywhere.
[[nodiscard]] Color personColor(std::string_view login);
[[nodiscard]] std::uint32_t personColorHex(std::string_view login); // packed 0xRRGGBBAA
// First letter of the name (UTF-8 aware), upper-cased when ASCII.
[[nodiscard]] std::string personInitial(const std::string& name);

// A round avatar, with a green dot for a logged-in person.
class PersonAvatar {
public:
  void build(Node& parent);
  void setVisible(bool visible);
  // `rim` parts the dot from the avatar: the colour behind it.
  void layout(
      Renderer& renderer, const AuthPerson& person, float x, float y, float size, const Color& rim, const Color& dotColor
  );

private:
  RectNode* m_circle = nullptr;
  Label* m_initial = nullptr;
  Image* m_image = nullptr;
  std::string m_shown; // the picture m_image holds
  RectNode* m_dot = nullptr;
};
