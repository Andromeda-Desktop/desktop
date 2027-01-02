#pragma once

#include "shell/auth/auth_layout.h"

#include <memory>
#include <source_location>
#include <span>

class Node;
class Subsurface;
class WaylandConnection;
class WaylandSurface;

// The picture behind a lock or login screen on a surface of its own below it, so the compositor can draw glass between
// the two. Both surfaces reach the screen in one frame. Destroy it before the surface in front.
class AuthBackdrop {
public:
  AuthBackdrop();
  ~AuthBackdrop();
  AuthBackdrop(const AuthBackdrop&) = delete;
  AuthBackdrop& operator=(const AuthBackdrop&) = delete;

  // Takes `layer`, a child in the scene of `front`, to the surface below when the compositor draws role glass; without
  // that the layer stays. Call in every layout of `front`, with its size known. Its frames count for the
  // file that calls.
  void sync(
      WaylandConnection& connection, WaylandSurface& front, Node& layer,
      std::source_location owner = std::source_location::current()
  );

  // `pill` can have glass: the picture is on its own surface and transparency is not reduced.
  [[nodiscard]] bool takesGlass() const;

  // A node with glass under a part of it; that part and its corners are in the node's own px, as laid out.
  struct Card {
    const Node* node = nullptr;
    AuthRect part;
    float radius = 0.0F;
  };

  // For Surface::setBeforePresentCallback of `front`: draws what changed in the picture, and puts glass behind `pill`, a
  // node with round ends, and behind `cards`, where and as opaque as they are drawn now; null for no pill. True when
  // `front` has to commit.
  bool present(WaylandSurface& front, const Node* pill, std::span<const Card> cards = {});

private:
  std::unique_ptr<Node> m_root;
  std::unique_ptr<Subsurface> m_surface; // shows m_root, so it goes first
  bool m_refused = false;
  bool m_presenting = false;
  // A frame it drew by itself, after a refused one, waits for a commit of the surface in front.
  bool m_waits = false;
};
