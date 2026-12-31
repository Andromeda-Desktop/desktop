#pragma once

#include <cstdint>

namespace andromeda {

  // What the parts below GlobalShortcutService ask of it.
  class GlobalShortcutsPart {
  public:
    GlobalShortcutsPart(const GlobalShortcutsPart&) = delete;
    GlobalShortcutsPart& operator=(const GlobalShortcutsPart&) = delete;

    // Ends every held shortcut: lock, inhibitor, input capture, a confirmation page, session inactive.
    virtual void suspend() = 0;
    virtual void denyApproval() = 0;

  protected:
    GlobalShortcutsPart() = default;
    ~GlobalShortcutsPart() = default;
  };

} // namespace andromeda
