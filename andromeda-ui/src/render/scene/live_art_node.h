#pragma once

#include "render/live/live_art.h"
#include "render/scene/node.h"

#include <memory>
#include <utility>

// Plays a live wallpaper of our own over the node's box. It moves only when setSeconds() is called, and then all of it.
class LiveArtNode final : public Node {
public:
  LiveArtNode() : Node(NodeType::LiveArt) {}

  void setArt(std::shared_ptr<live::Art> art) {
    m_art = std::move(art);
    m_seconds = 0.0;
    markPaintDirty();
  }
  void setSeconds(double seconds) {
    if (m_art != nullptr && seconds > m_seconds) {
      m_seconds = seconds;
      m_art->to(seconds);
      markPaintDirty();
    }
  }

  [[nodiscard]] std::shared_ptr<const live::Art> art() const noexcept { return m_art; }

private:
  std::shared_ptr<live::Art> m_art;
  double m_seconds = 0.0;
};
