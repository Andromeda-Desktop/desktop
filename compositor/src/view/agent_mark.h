#pragma once

#include "scene/chrome_attachment.h"

#include <optional>
#include <string>

struct wlr_scene_border;
struct wlr_scene_buffer;
struct wlr_scene_rect;
struct wlr_scene_tree;

namespace andromeda {

  // The mark on a window that the user shares with an agent: a thin edge, which turns strong while the agent works
  // there, with the agent's own pointer and its name. No capture shows it and it takes no input.
  class AgentMark {
  public:
    struct Look {
      std::string agent; // its id
      std::string name;
      bool works = false;
      bool operator==(const Look&) const = default;
    };

    explicit AgentMark(wlr_scene_tree* parent);
    ~AgentMark();
    AgentMark(const AgentMark&) = delete;
    AgentMark& operator=(const AgentMark&) = delete;

    void setLook(const Look& look);
    // `inside`: the frame reaches the screen's edges, so the edge lies over the content.
    void layout(const ViewChromeGeometry& geometry, bool inside);
    void setAlpha(float alpha);
    // Where the pointer of `agent` is, in the content. It shows while this mark is that agent's and it works here.
    void pointAt(const std::string& agent, double x, double y);
    void pointBy(double dx, double dy);
    // A menu opened: the pointer goes on top of it.
    void raisePointer();
    // Draws again in the colours of the settings.
    void reload();

  private:
    struct Place {
      std::string agent;
      double x = 0;
      double y = 0;
    };

    void drawEdge();
    void dropPointer();
    void drawPointer();
    void fadePointer();
    void placePointer();

    wlr_scene_tree* m_parent = nullptr;
    wlr_scene_border* m_edge = nullptr;
    wlr_scene_tree* m_pointer = nullptr; // drawn for the look, scale and colours of now, or null
    wlr_scene_buffer* m_arrow = nullptr;
    wlr_scene_rect* m_pill = nullptr;
    wlr_scene_buffer* m_label = nullptr;
    Look m_look;
    ViewChromeGeometry m_geometry;
    bool m_inside = false;
    float m_alpha = 1.0F;
    std::optional<Place> m_place;
  };

} // namespace andromeda
