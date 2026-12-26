#pragma once

#include "shell/auth/person_avatar.h"

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

class Flex;
class Glyph;
class InputArea;
class Node;
class Renderer;

// Switch user in the power menu: one person on a tile, and "N more" that opens a list of the others over what is below.
// The list shows five people, then it scrolls. The owner puts both parts in its column and calls layout() after its own.
class PeopleTile {
public:
  struct Look {
    float scale = 1.0F;
    float cardOpacity = 1.0F;
  };

  PeopleTile(
      std::vector<AuthPerson> people, Look look, std::function<void(const AuthPerson&)> pick,
      std::function<void()> changed
  );

  // "Switch to", the tile and a line under it.
  [[nodiscard]] std::unique_ptr<Flex> createTile();
  // Takes a press beside the open list, then the list: both outside the layout, over the rest of `host`.
  void createList(Flex& host);

  [[nodiscard]] bool open() const noexcept { return m_open; }
  void setOpen(bool open);

  // Takes the tile out of `slot` and the list out of `host`.
  void removeFrom(Flex& host, Flex& slot);

  // Where the open list ends in `host`, 0 while it is closed. `slot` is the child of `host` with the tile, laid out.
  [[nodiscard]] float listBottom(const Flex& slot) const;
  void layout(Renderer& renderer, const Flex& slot, const Flex& host);

private:
  struct Shown {
    PersonAvatar avatar;
    Node* slot = nullptr;
    std::size_t person = 0;
  };
  [[nodiscard]] std::unique_ptr<Node> makeAvatar(std::size_t person, float size);
  [[nodiscard]] std::unique_ptr<Flex> makeRow(std::size_t person);
  [[nodiscard]] float listTop(const Flex& slot) const;
  [[nodiscard]] float listHeight() const;

  std::vector<AuthPerson> m_people;
  Look m_look;
  std::function<void(const AuthPerson&)> m_pick;
  std::function<void()> m_changed;
  bool m_open = false;
  Flex* m_column = nullptr;
  Flex* m_tile = nullptr;
  Glyph* m_chevron = nullptr;
  InputArea* m_outside = nullptr;
  Flex* m_list = nullptr;
  std::vector<Shown> m_avatars;
};
