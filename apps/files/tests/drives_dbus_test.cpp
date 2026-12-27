// Erase Drive against a stand-in udisks2 on a private bus (meson runs it under dbus-run-session): only the drive the
// person chose is formatted, whatever sits at its /dev node by then.
#include "core/deferred_call.h"
#include "drives.h"
#include "i18n/i18n.h"

#include <chrono>
#include <cstdlib>
#include <functional>
#include <gio/gio.h>
#include <mutex>
#include <print>
#include <string>
#include <thread>
#include <vector>

namespace {
  int g_failures = 0;

  void expect(bool ok, const std::string& what) {
    if (!ok) {
      std::println(stderr, "drives_dbus_test: {}", what);
      ++g_failures;
    }
  }

  const std::string kRoot = "/org/freedesktop/UDisks2/";
  const std::string kStick = kRoot + "block_devices/sdb1";
  const std::string kClear = kRoot + "block_devices/dm_2d0";

  constexpr const char* kInterfaces = R"(<node>
    <interface name="org.freedesktop.UDisks2.Manager"><method name="ResolveDevice">
      <arg type="a{sv}" direction="in"/><arg type="a{sv}" direction="in"/><arg type="ao" direction="out"/>
    </method></interface>
    <interface name="org.freedesktop.UDisks2.Block">
      <property name="Drive" type="o" access="read"/><property name="CryptoBackingDevice" type="o" access="read"/>
      <property name="IdUUID" type="s" access="read"/><property name="Size" type="t" access="read"/>
      <method name="Format"><arg type="s" direction="in"/><arg type="a{sv}" direction="in"/></method>
    </interface>
    <interface name="org.freedesktop.UDisks2.Filesystem">
      <method name="Unmount"><arg type="a{sv}" direction="in"/></method></interface>
    <interface name="org.freedesktop.UDisks2.Encrypted">
      <method name="Lock"><arg type="a{sv}" direction="in"/></method></interface>
    <interface name="org.freedesktop.UDisks2.Drive">
      <property name="Serial" type="s" access="read"/><property name="TimeDetected" type="t" access="read"/>
      <property name="TimeMediaDetected" type="t" access="read"/>
    </interface>
  </node>)";

  struct Stick {
    std::string name;
    std::string serial;
    std::string uuid;
    std::uint64_t size = 0;
    std::uint64_t detected = 0;
    std::uint64_t mediaDetected = 0;
    bool encrypted = false; // shown at /dev/dm-0 once unlocked, on top of /dev/sdb1
  };

  struct Udisks {
    std::mutex mutex;
    std::optional<Stick> stick; // the one at /dev/sdb1
    std::function<void()> onUnmount;
    std::vector<std::string> calls; // "Unmount A", "Lock A", "Format A"

    void plug(std::optional<Stick> next) {
      const std::scoped_lock lock(mutex);
      stick = std::move(next);
    }
    std::vector<std::string> takeCalls() {
      const std::scoped_lock lock(mutex);
      return std::exchange(calls, {});
    }
  };
  Udisks g_udisks;

  void onCall(GDBusConnection*, const char*, const char* object, const char*, const char* method, GVariant*,
              GDBusMethodInvocation* invocation, gpointer) {
    const std::scoped_lock lock(g_udisks.mutex);
    const std::string_view name = method;
    if (name == "ResolveDevice") {
      GVariantBuilder paths;
      g_variant_builder_init(&paths, G_VARIANT_TYPE("ao"));
      if (g_udisks.stick.has_value()) {
        g_variant_builder_add(&paths, "o", (g_udisks.stick->encrypted ? kClear : kStick).c_str());
      }
      g_dbus_method_invocation_return_value(invocation, g_variant_new("(ao)", &paths));
      return;
    }
    if (!g_udisks.stick.has_value()) {
      g_dbus_method_invocation_return_dbus_error(invocation, "org.freedesktop.UDisks2.Error.Failed", "no such drive");
      return;
    }
    g_udisks.calls.push_back(std::string(name) + " " + g_udisks.stick->name +
                             (g_udisks.stick->encrypted && object == kStick ? " (whole)" : ""));
    if (name == "Unmount" && g_udisks.onUnmount) {
      std::exchange(g_udisks.onUnmount, nullptr)();
    }
    g_dbus_method_invocation_return_value(invocation, nullptr);
  }

  GVariant* onGet(GDBusConnection*, const char*, const char* object, const char*, const char* property, GError** error,
                  gpointer) {
    const std::scoped_lock lock(g_udisks.mutex);
    if (!g_udisks.stick.has_value()) {
      g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, "no such drive");
      return nullptr;
    }
    const Stick& s = *g_udisks.stick;
    const std::string_view name = property;
    const bool clear = object == kClear;
    if (name == "Drive") {
      return g_variant_new_object_path(clear ? "/" : (kRoot + "drives/stick").c_str());
    }
    if (name == "CryptoBackingDevice") {
      return g_variant_new_object_path(clear ? kStick.c_str() : "/");
    }
    if (name == "IdUUID") {
      return g_variant_new_string(clear ? "inside" : s.uuid.c_str());
    }
    if (name == "Serial") {
      return g_variant_new_string(s.serial.c_str());
    }
    return g_variant_new_uint64(name == "Size" ? s.size : (name == "TimeDetected" ? s.detected : s.mediaDetected));
  }

  // Serves the objects from a thread of its own: Drives calls and waits.
  void serve(GMainLoop* loop, GMainContext* context, const std::string& address) {
    g_main_context_push_thread_default(context);
    GDBusConnection* bus = g_dbus_connection_new_for_address_sync(
        address.c_str(), static_cast<GDBusConnectionFlags>(G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT |
                                                           G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION),
        nullptr, nullptr, nullptr);
    GDBusNodeInfo* info = g_dbus_node_info_new_for_xml(kInterfaces, nullptr);
    static const GDBusInterfaceVTable kTable{.method_call = onCall, .get_property = onGet};
    const auto add = [&](const std::string& path, const char* interface) {
      g_dbus_connection_register_object(bus, path.c_str(), g_dbus_node_info_lookup_interface(info, interface), &kTable,
                                        nullptr, nullptr, nullptr);
    };
    add(kRoot + "Manager", "org.freedesktop.UDisks2.Manager");
    add(kRoot + "drives/stick", "org.freedesktop.UDisks2.Drive");
    for (const std::string& block : {kStick, kClear}) {
      add(block, "org.freedesktop.UDisks2.Block");
      add(block, "org.freedesktop.UDisks2.Filesystem");
    }
    add(kStick, "org.freedesktop.UDisks2.Encrypted");
    GVariant* owned = g_dbus_connection_call_sync(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus",
                                                  "org.freedesktop.DBus", "RequestName",
                                                  g_variant_new("(su)", "org.freedesktop.UDisks2", 0U), nullptr,
                                                  G_DBUS_CALL_FLAGS_NONE, -1, nullptr, nullptr);
    g_variant_unref(owned);
    g_main_loop_run(loop);
    g_dbus_node_info_unref(info);
    g_object_unref(bus);
    g_main_context_pop_thread_default(context);
  }

  struct Result {
    bool done = false;
    std::string error;
    bool changed = false;
  };

  Result erase(const std::string& device, const Drives::Identity& wanted) {
    Result r;
    Drives::format(device, wanted, "exfat", "NEW", [&r](const std::string& error, bool changed) {
      r = {.done = true, .error = error, .changed = changed};
    });
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!r.done && std::chrono::steady_clock::now() < end) {
      for (auto& callback : DeferredCall::takePending()) {
        callback();
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return r;
  }

  using Calls = std::vector<std::string>;
} // namespace

int main() {
  const std::string address = std::getenv("DBUS_SESSION_BUS_ADDRESS");
  ::setenv("DBUS_SYSTEM_BUS_ADDRESS", address.c_str(), 1);
  i18n::Service::instance().addDomain("files", ANDROMEDA_TRANSLATIONS_DIR);
  i18n::Service::instance().setLanguage("en");
  GMainContext* context = g_main_context_new();
  GMainLoop* loop = g_main_loop_new(context, FALSE);
  std::thread server(serve, loop, context, address);

  const Stick a{.name = "A", .serial = "111", .uuid = "AAAA-0001", .size = 8000, .detected = 10, .mediaDetected = 10};
  const Stick b{.name = "B", .serial = "222", .uuid = "BBBB-0002", .size = 8000, .detected = 20, .mediaDetected = 20};
  const auto identify = [](const std::string& device) {
    std::optional<Drives::Identity> id;
    for (int i = 0; i < 500 && !id.has_value(); ++i) { // the stand-in takes its name first
      id = Drives::identify(device);
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return id.value_or(Drives::Identity{});
  };

  g_udisks.plug(a);
  Drives::Identity chosen = identify("/dev/sdb1");
  expect(chosen.uuid == "AAAA-0001" && chosen.serial == "111" && chosen.size == 8000, "the drive is not read");
  Result r = erase("/dev/sdb1", chosen);
  expect(r.done && !r.changed && r.error.empty(), "the chosen drive is not erased: " + r.error);
  expect(g_udisks.takeCalls() == Calls{"Unmount A", "Format A"}, "erase does not unmount and then format");

  // Another stick took the node while the sheet was open.
  g_udisks.plug(b);
  r = erase("/dev/sdb1", chosen);
  expect(r.done && r.changed, "a swapped drive is not reported");
  expect(g_udisks.takeCalls().empty(), "a swapped drive is touched");

  // The swap comes while the unmount still writes.
  g_udisks.plug(a);
  g_udisks.onUnmount = [b] { g_udisks.stick = b; };
  r = erase("/dev/sdb1", chosen);
  expect(r.done && r.changed, "a drive swapped during the unmount is not reported");
  expect(g_udisks.takeCalls() == Calls{"Unmount A"}, "a drive swapped during the unmount is formatted");

  // Two sticks of one cheap batch: no serial, the same size and the same UUID. Only the time tells them apart.
  Stick cheap{.name = "C", .uuid = "CCCC-0003", .size = 4000, .detected = 30, .mediaDetected = 30};
  g_udisks.plug(cheap);
  chosen = identify("/dev/sdb1");
  cheap.name = "D";
  cheap.detected = 40;
  g_udisks.plug(cheap);
  r = erase("/dev/sdb1", chosen);
  expect(r.changed && g_udisks.takeCalls().empty(), "a twin without a serial is erased");

  // A card reader stays plugged in while its cards change.
  Stick card{.name = "E", .serial = "reader", .size = 4000, .detected = 50, .mediaDetected = 50};
  g_udisks.plug(card);
  chosen = identify("/dev/sdb1");
  card.mediaDetected = 60;
  g_udisks.plug(card);
  r = erase("/dev/sdb1", chosen);
  expect(r.changed && g_udisks.takeCalls().empty(), "another card in the same reader is erased");

  // An encrypted drive: told apart by the drive under the unlocked one, and erased as a whole.
  Stick locked = a;
  locked.encrypted = true;
  g_udisks.plug(locked);
  chosen = identify("/dev/dm-0");
  expect(chosen.uuid == "AAAA-0001", "an encrypted drive is named by its unlocked side");
  r = erase("/dev/dm-0", chosen);
  expect(r.done && !r.changed && r.error.empty(), "an encrypted drive is not erased: " + r.error);
  expect(g_udisks.takeCalls() == Calls{"Unmount A", "Lock A (whole)", "Format A (whole)"},
         "an encrypted drive is not erased as a whole");
  locked = b;
  locked.encrypted = true;
  g_udisks.plug(locked);
  r = erase("/dev/dm-0", chosen);
  expect(r.changed && g_udisks.takeCalls().empty(), "another encrypted drive is touched");

  g_udisks.plug(std::nullopt);
  expect(!Drives::identify("/dev/sdb1").has_value(), "a drive that is gone is still known");
  r = erase("/dev/sdb1", chosen);
  expect(r.changed && g_udisks.takeCalls().empty(), "a drive that is gone is not reported");

  while (!g_main_loop_is_running(loop)) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  g_main_loop_quit(loop);
  server.join();
  g_main_loop_unref(loop);
  g_main_context_unref(context);
  if (g_failures == 0) {
    std::println("drives_dbus_test: all passed");
  }
  return g_failures == 0 ? 0 : 1;
}
