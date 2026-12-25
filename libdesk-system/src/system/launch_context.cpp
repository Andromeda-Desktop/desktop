#include "system/launch_context.h"

#include "system/app_graphics.h"

#include <gio/gdesktopappinfo.h>

#include <algorithm>
#include <string_view>

struct DeskLaunchContext {
  GAppLaunchContext parent;
  gchar* token;
};

struct DeskLaunchContextClass {
  GAppLaunchContextClass parent;
};

GType desk_launch_context_get_type();

G_DEFINE_TYPE(DeskLaunchContext, desk_launch_context, G_TYPE_APP_LAUNCH_CONTEXT)

namespace {

  DeskLaunchContext* fromContext(gpointer object) { return reinterpret_cast<DeskLaunchContext*>(object); }

  void finalize(GObject* object) {
    g_free(fromContext(object)->token);
    G_OBJECT_CLASS(desk_launch_context_parent_class)->finalize(object);
  }

  char* startupNotifyId(GAppLaunchContext* context, GAppInfo* /*info*/, GList* /*files*/) {
    return g_strdup(fromContext(context)->token);
  }

  void chooseGraphics(GAppLaunchContext* context, GAppInfo* app) {
    const char* id = app != nullptr ? g_app_info_get_id(app) : nullptr;
    if (id == nullptr) {
      return;
    }
    const bool prefersFast = G_IS_DESKTOP_APP_INFO(app)
        && (g_desktop_app_info_get_boolean(G_DESKTOP_APP_INFO(app), "PrefersNonDefaultGPU")
            || g_desktop_app_info_get_boolean(G_DESKTOP_APP_INFO(app), "X-KDE-RunOnDiscreteGpu"));
    if (!app_graphics::startsOnFast(id, prefersFast)) {
      return;
    }
    if (const auto card = app_graphics::fastCard(); card.has_value()) {
      for (const std::string& setting : app_graphics::environment(*card)) {
        const auto equals = setting.find('=');
        g_app_launch_context_setenv(context, setting.substr(0, equals).c_str(), setting.c_str() + equals + 1);
      }
    }
  }

} // namespace

static void desk_launch_context_class_init(DeskLaunchContextClass* klass) {
  G_OBJECT_CLASS(klass)->finalize = finalize;
  G_APP_LAUNCH_CONTEXT_CLASS(klass)->get_startup_notify_id = startupNotifyId;
}

static void desk_launch_context_init(DeskLaunchContext* context) { context->token = nullptr; }

namespace app_launch {

  Context context(const std::string& activationToken, GAppInfo* app) {
    if (activationToken.empty()) {
      Context plain(g_app_launch_context_new());
      chooseGraphics(plain.get(), app);
      return plain;
    }
    auto* launch = static_cast<DeskLaunchContext*>(g_object_new(desk_launch_context_get_type(), nullptr));
    launch->token = g_strdup(activationToken.c_str());
    // GIO sets the token itself only for an app whose desktop entry says StartupNotify=true.
    g_app_launch_context_setenv(&launch->parent, "XDG_ACTIVATION_TOKEN", activationToken.c_str());
    chooseGraphics(&launch->parent, app);
    return Context(&launch->parent);
  }

  std::string appIdOf(GAppInfo* app) {
    if (app == nullptr) {
      return {};
    }
    if (G_IS_DESKTOP_APP_INFO(app)) {
      if (gchar* flatpak = g_desktop_app_info_get_string(G_DESKTOP_APP_INFO(app), "X-Flatpak"); flatpak != nullptr) {
        std::string id(flatpak);
        g_free(flatpak);
        return id;
      }
    }
    const char* id = g_app_info_get_id(app);
    if (id == nullptr) {
      return {};
    }
    std::string_view desktopId(id);
    if (desktopId.ends_with(".desktop")) {
      desktopId.remove_suffix(std::string_view(".desktop").size());
    }
    return std::string(desktopId);
  }

  bool launchUris(GAppInfo* app, GList* uris, const Minter& mint, GError** error, const NativeOpen& native) {
    const auto token = mint(appIdOf(app));
    if (native) {
      if (const auto result = native(app, uris, token, error)) return *result;
    }
    const Context launch = context(token, app);
    return g_app_info_launch_uris(app, uris, launch.get(), error) == TRUE;
  }

  static GAppInfo* handlerFor(const std::string& uri) {
    // gappinfo.c g_app_info_launch_default_for_uri: the scheme's handler, else the file's default handler.
    GAppInfo* app = nullptr;
    if (gchar* scheme = g_uri_parse_scheme(uri.c_str()); scheme != nullptr) {
      if (scheme[0] != '\0') {
        app = g_app_info_get_default_for_uri_scheme(scheme);
      }
      g_free(scheme);
    }
    if (app == nullptr) {
      GFile* file = g_file_new_for_uri(uri.c_str());
      app = g_file_query_default_handler(file, nullptr, nullptr);
      g_object_unref(file);
    }
    return app;
  }

  std::string appIdForUri(const std::string& uri) {
    GAppInfo* app = handlerFor(uri);
    std::string id = appIdOf(app);
    g_clear_object(&app);
    return id;
  }

  static bool fallback(const std::string& uri, const Minter& mint, GError** error) {
    const Context launch = context(mint(std::string()));
    return g_app_info_launch_default_for_uri(uri.c_str(), launch.get(), error) == TRUE;
  }

  bool openUri(const std::string& uri, const Minter& mint, GError** error, const NativeOpen& native) {
    GAppInfo* app = handlerFor(uri);
    if (app == nullptr) {
      // No handler here: GIO's own path gives its error, or the portal in a sandbox.
      return fallback(uri, mint, error);
    }
    GList one{.data = const_cast<char*>(uri.c_str()), .next = nullptr, .prev = nullptr};
    const bool launched = launchUris(app, &one, mint, error, native);
    g_object_unref(app);
    return launched;
  }

  void openUris(const std::vector<std::string>& uris, const Minter& mint,
                const std::function<void(std::size_t, const GError*)>& failed, const NativeOpen& native) {
    struct Group {
      GAppInfo* app;
      std::size_t first;
      GList* items;
    };
    std::vector<Group> groups;
    for (std::size_t i = 0; i < uris.size(); ++i) {
      GAppInfo* app = handlerFor(uris[i]);
      auto* data = const_cast<char*>(uris[i].c_str());
      auto group = std::ranges::find_if(groups, [app](const Group& entry) {
        return app != nullptr && entry.app != nullptr && G_OBJECT_TYPE(app) == G_OBJECT_TYPE(entry.app)
            && g_app_info_equal(app, entry.app);
      });
      if (group == groups.end()) {
        groups.push_back({app, i, g_list_prepend(nullptr, data)});
      } else {
        group->items = g_list_prepend(group->items, data);
        g_object_unref(app);
      }
    }
    for (Group& group : groups) {
      GError* error = nullptr;
      group.items = g_list_reverse(group.items);
      const bool opened = group.app != nullptr ? launchUris(group.app, group.items, mint, &error, native)
                                               : fallback(uris[group.first], mint, &error);
      if (!opened) {
        failed(group.first, error);
      }
      g_clear_error(&error);
      g_list_free(group.items);
      g_clear_object(&group.app);
    }
  }

} // namespace app_launch
