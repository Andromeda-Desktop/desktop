#pragma once

#include <gio/gdesktopappinfo.h>
#include <string>

// The desktop file of the app `id`: where the session looks, else where Flatpak puts it for a session that started before
// the first Flatpak app came. The caller owns it; nullptr when there is none.
[[nodiscard]] GDesktopAppInfo* desktopFile(const std::string& id);
