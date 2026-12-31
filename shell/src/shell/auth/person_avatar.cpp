#include "shell/auth/person_avatar.h"

#include "dbus/accounts/account_files.h"
#include "dbus/andromeda/people_service.h"
#include "render/core/render_styles.h"
#include "render/core/renderer.h"
#include "render/scene/node.h"
#include "render/scene/rect_node.h"
#include "shell/auth/auth_column.h"
#include "shell/auth/lock_ink.h"
#include "tokens/person.h"
#include "ui/controls/image.h"
#include "ui/controls/label.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <pwd.h>

std::vector<AuthPerson> authPeople(const PeopleService* people) {
  std::vector<AuthPerson> out;
  if (people != nullptr) {
    for (const PeopleService::Person& person : people->others()) {
      out.push_back({person.login, person.name, accountPicturePath(person.login), person.loggedIn});
    }
  }
  return out;
}

std::uint32_t personColorHex(std::string_view login) {
  const std::array<std::uint32_t, 8> colors{
      Tokens::componentPersonColor1, Tokens::componentPersonColor2, Tokens::componentPersonColor3,
      Tokens::componentPersonColor4, Tokens::componentPersonColor5, Tokens::componentPersonColor6,
      Tokens::componentPersonColor7, Tokens::componentPersonColor8,
  };
  // By account number, so the first eight people of a computer never share one. Asked once: a directory login may be slow.
  static std::map<std::string, std::size_t, std::less<>> known;
  auto it = known.find(login);
  if (it == known.end()) {
    const std::string name(login);
    const passwd* account = getpwnam(name.c_str());
    // Without an account (a test), any fixed one will do.
    it = known.emplace(name, account != nullptr ? account->pw_uid : std::hash<std::string>{}(name)).first;
  }
  return colors[it->second % colors.size()];
}

Color personColor(std::string_view login) { return rgbaHex(personColorHex(login)); }

std::string personInitial(const std::string& name) {
  if (name.empty()) {
    return {};
  }
  const auto lead = static_cast<unsigned char>(name[0]);
  std::string out = name.substr(0, lead < 0x80 ? 1 : lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4);
  if (out.size() == 1 && out[0] >= 'a' && out[0] <= 'z') {
    out[0] = static_cast<char>(out[0] - 'a' + 'A');
  }
  return out;
}

void PersonAvatar::build(Node& parent) {
  const auto rect = [&] {
    auto node = std::make_unique<RectNode>();
    node->setHitTestVisible(false);
    return static_cast<RectNode*>(parent.addChild(std::move(node)));
  };
  m_circle = rect();
  m_initial = static_cast<Label*>(parent.addChild(std::make_unique<Label>()));
  m_initial->setFontWeight(FontWeight::SemiBold);
  m_image = static_cast<Image*>(parent.addChild(std::make_unique<Image>()));
  m_dot = rect();
}

void PersonAvatar::setVisible(bool visible) {
  for (Node* node : {static_cast<Node*>(m_circle), static_cast<Node*>(m_initial), static_cast<Node*>(m_image),
                     static_cast<Node*>(m_dot)}) {
    node->setVisible(visible);
  }
}

void PersonAvatar::layout(
    Renderer& renderer, const AuthPerson& person, float x, float y, float size, const Color& rim, const Color& dotColor
) {
  if (person.picture != m_shown) {
    const bool loaded = !person.picture.empty()
        && m_image->load(
               renderer, person.picture,
               {.targetSize = static_cast<int>(std::ceil(size)), .mipmap = true, .decode = {.centerSquareCrop = true}}
           ) != ImageLoad::Failed;
    m_shown = loaded ? person.picture : std::string{};
    if (!loaded) {
      m_image->clear(renderer);
    }
  }
  const bool picture = !m_shown.empty();
  m_circle->setVisible(!picture);
  m_initial->setVisible(!picture);
  m_image->setVisible(picture);
  m_dot->setVisible(person.loggedIn);
  m_circle->setPosition(x, y);
  m_circle->setSize(size, size);
  m_circle->setStyle(RoundedRectStyle{.fill = personColor(person.login), .radius = size * 0.5F});
  m_image->setPosition(x, y);
  m_image->setSize(size, size);
  m_image->setRadius(size * 0.5F);
  m_initial->setFontSize(std::round(size * 0.4F));
  m_initial->setColor(lock_ink::onAccent());
  m_initial->setText(personInitial(person.name));
  m_initial->measure(renderer);
  m_initial->setPosition(
      std::round(x + (size - m_initial->width()) * 0.5F), std::round(y + (size - m_initial->height()) * 0.5F)
  );
  // The dot is a quarter of the avatar, with its rim outside it.
  const float dot = std::max(9.0F, std::round(size * 0.22F));
  const float border = Tokens::spaceP2;
  const float at = size - dot - border + 1.0F;
  m_dot->setPosition(x + at, y + at);
  const float outer = dot + 2.0F * border;
  m_dot->setSize(outer, outer);
  m_dot->setStyle(RoundedRectStyle{
      .fill = dotColor, .border = rim, .radius = dot * 0.5F + border, .borderWidth = border
  });
}
