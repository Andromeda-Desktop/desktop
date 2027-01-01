#pragma once

#include "input/selection_copy.h"

#include <functional>
#include <wayland-server-core.h>

struct wlr_data_source;
struct wlr_seat_client;

namespace andromeda {

  struct PolicyContext;

  // What an agent copied in the user's windows. The user's clipboard and its history never see it, and the windows an
  // agent works in are offered this one instead of the user's.
  class AgentClipboard {
  public:
    // `replaced` runs when the window the agent is in has to be offered it anew.
    AgentClipboard(const PolicyContext& context, std::function<void()> replaced);
    ~AgentClipboard();
    AgentClipboard(const AgentClipboard&) = delete;
    AgentClipboard& operator=(const AgentClipboard&) = delete;

    // A client copied. Takes ownership; null empties it.
    void take(wlr_data_source* source);
    void offerTo(wlr_seat_client* client);
    // X11 clients share one clipboard, so all of them use this one in between. False when the user's clipboard belongs
    // to an X11 client: it would be lost.
    bool enterX11();
    // The agent leaves the window: no client goes on as the owner of what it copied, or it would paste that for the
    // user too.
    void leave();

  private:
    static void onDestroy(wl_listener* listener, void* data);
    static void onX11Copied(wlr_data_source* source, void* data);
    void set(wlr_data_source* source, bool own);
    void dropPending();
    void shareWithX11();

    const PolicyContext& m_context;
    std::function<void()> m_replaced;
    wlr_data_source* m_source = nullptr;
    bool m_own = true; // the source is a copy of the compositor's
    wl_listener m_destroy{};
    bool m_inX11 = false;
    wlr_data_source* m_x11Source = nullptr; // being copied
    SelectionCopy m_copy;
  };

} // namespace andromeda
