#include "system/app_opened.h"

#include "app_catalog/app_identity.h"
#include "app_catalog/desktop_entry.h"
#include "compositors/compositor_platform.h"
#include "compositors/wayland_toplevels.h"
#include "protocols/async_file_writer.h"

#include <ctime>
#include <fstream>
#include <iterator>

void AppOpened::initialize(CompositorPlatform* platform) {
  m_platform = platform;
  std::ifstream in(appOpenedPath());
  m_log.parse(std::string(std::istreambuf_iterator<char>(in), {}));
}

void AppOpened::onFocusChange() {
  const auto active = m_platform != nullptr ? m_platform->activeToplevel() : std::nullopt;
  if (!active.has_value() || active->appId.empty()) {
    return;
  }
  const std::int64_t today = AppOpenedLog::dayOf(std::time(nullptr));
  if (active->appId == m_front && today == m_day) {
    return;
  }
  m_front = active->appId;
  m_day = today;
  // A window names itself as it likes; the app is known by its desktop file.
  const auto entry = app_identity::findDesktopEntry(active->appId, windowDesktopEntries());
  if (!entry.has_value() || entry->noDisplay || entry->hidden) {
    return;
  }
  if (m_log.note(entry->id, today)) {
    andromeda::writeFileAsync(appOpenedPath(), m_log.serialize());
  }
}
