#pragma once

#include "scene/surface_shadow.h"

#include <string_view>

struct wl_event_source;
struct wlr_scene_tree;

namespace andromeda {
  struct PolicyContext;

  // Says that the desktop shell is away and which keys still work: without a shell there is no bar, launcher or
  // notification that could. Shown once the session's shell has been missing for a while, taken down when one stays.
  class ShellNotice {
  public:
    // `nested`: another compositor runs around this one and keeps Super, so Alt is the default mod key.
    ShellNotice(const PolicyContext& context, wlr_scene_tree* parent, bool nested);
    ~ShellNotice();

    ShellNotice(const ShellNotice&) = delete;
    ShellNotice& operator=(const ShellNotice&) = delete;

    // The session expects a shell and none is bound: at the start of the session, or its last one went away.
    void shellMissing();
    void shellBound();
    [[nodiscard]] bool visible() const { return m_tree != nullptr; }
    void relayout();

    // What a shell command's shortcut does while the notice is up. False: nothing without a shell.
    [[nodiscard]] bool runWithoutShell(std::string_view command);

  private:
    static int onMissing(void* data);
    static int onSettled(void* data);
    void show();
    void render();
    void destroyTree();

    const PolicyContext& m_context;
    wlr_scene_tree* m_parent;
    const bool m_nested;
    wlr_scene_tree* m_tree = nullptr;
    SurfaceShadow m_shadow;
    wl_event_source* m_missingTimer = nullptr;
    wl_event_source* m_settledTimer = nullptr;
    // Since the shell went away, through every attempt that ended before it settled.
    bool m_counting = false;
    bool m_due = false;
    bool m_bound = false;
  };

} // namespace andromeda
