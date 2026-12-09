#include "system/launch_context.h"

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

} // namespace

static void desk_launch_context_class_init(DeskLaunchContextClass* klass) {
  G_OBJECT_CLASS(klass)->finalize = finalize;
  G_APP_LAUNCH_CONTEXT_CLASS(klass)->get_startup_notify_id = startupNotifyId;
}

static void desk_launch_context_init(DeskLaunchContext* context) { context->token = nullptr; }

namespace app_launch {

  Context context(const std::string& activationToken) {
    if (activationToken.empty()) {
      return Context(g_app_launch_context_new());
    }
    auto* launch = static_cast<DeskLaunchContext*>(g_object_new(desk_launch_context_get_type(), nullptr));
    launch->token = g_strdup(activationToken.c_str());
    // GIO sets the token itself only for an app whose desktop entry says StartupNotify=true.
    g_app_launch_context_setenv(&launch->parent, "XDG_ACTIVATION_TOKEN", activationToken.c_str());
    return Context(&launch->parent);
  }

} // namespace app_launch
