#include "dbus/network/openvpn_import.h"

#include "core/blocking_pool.h"
#include "core/log.h"
#include "core/process/process.h"
#include "core/sys/secure_wipe.h"
#include "dbus/network/vpn_notes.h"
#include "protocols/async_file_writer.h"
#include "protocols/xdg_dirs.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <dlfcn.h>
#include <gio/gio.h>
#include <memory>
#include <nlohmann/json.hpp>
#include <print>
#include <sys/stat.h>
#include <system_error>
#include <utility>

namespace openvpn_import {

  namespace {

    constexpr Logger kLog("network");
    constexpr auto kInputFile = "import.ovpn";
    constexpr auto kHelperMode = "vpn-import";
    constexpr auto kTimeout = std::chrono::seconds(15);
    constexpr std::size_t kMaxOutputBytes = 1UZ << 20U;

    // The part of libnm that the helper calls. Loaded at run time: no build or package of the shell needs it.
    struct Libnm {
      GSList* (*listPlugins)() = nullptr;
      gpointer (*findByService)(GSList*, const char*) = nullptr;
      gpointer (*loadEditorPlugin)(gpointer, GError**) = nullptr;
      gpointer (*import)(gpointer, const char*, GError**) = nullptr;
      GVariant* (*toDbus)(gpointer, int) = nullptr;

      bool load() {
        // Never unloaded: GObject types stay registered.
        void* lib = ::dlopen("libnm.so.0", RTLD_NOW | RTLD_GLOBAL);
        const auto find = [lib](auto& function, const char* name) {
          function = lib != nullptr ? reinterpret_cast<std::remove_reference_t<decltype(function)>>(::dlsym(lib, name))
                                    : nullptr;
          return function != nullptr;
        };
        return find(listPlugins, "nm_vpn_plugin_info_list_load")
            && find(findByService, "nm_vpn_plugin_info_list_find_by_service")
            && find(loadEditorPlugin, "nm_vpn_plugin_info_load_editor_plugin")
            && find(import, "nm_vpn_editor_plugin_import")
            && find(toDbus, "nm_connection_to_dbus");
      }
    };

    nlohmann::json strings(GVariant* setting, const char* key) {
      nlohmann::json out = nlohmann::json::object();
      const std::unique_ptr<GVariant, decltype(&g_variant_unref)> dict(
          g_variant_lookup_value(setting, key, G_VARIANT_TYPE("a{ss}")), &g_variant_unref
      );
      if (dict == nullptr) {
        return out;
      }
      GVariantIter iter;
      const char* name = nullptr;
      const char* value = nullptr;
      g_variant_iter_init(&iter, dict.get());
      while (g_variant_iter_next(&iter, "{&s&s}", &name, &value) != 0) {
        out[name] = value;
      }
      return out;
    }

    nlohmann::json routes(GVariant* connection, const char* settingName) {
      nlohmann::json out = nlohmann::json::array();
      const std::unique_ptr<GVariant, decltype(&g_variant_unref)> setting(
          g_variant_lookup_value(connection, settingName, G_VARIANT_TYPE_VARDICT), &g_variant_unref
      );
      if (setting == nullptr) {
        return out;
      }
      const std::unique_ptr<GVariant, decltype(&g_variant_unref)> list(
          g_variant_lookup_value(setting.get(), "route-data", G_VARIANT_TYPE("aa{sv}")), &g_variant_unref
      );
      for (gsize i = 0; list != nullptr && i < g_variant_n_children(list.get()); ++i) {
        const std::unique_ptr<GVariant, decltype(&g_variant_unref)> route(
            g_variant_get_child_value(list.get(), i), &g_variant_unref
        );
        const char* address = nullptr;
        const char* nextHop = nullptr;
        guint32 prefix = 0;
        guint32 metric = 0;
        if (g_variant_lookup(route.get(), "dest", "&s", &address) == 0
            || g_variant_lookup(route.get(), "prefix", "u", &prefix) == 0) {
          continue;
        }
        nlohmann::json entry = {{"address", address}, {"prefix", prefix}};
        if (g_variant_lookup(route.get(), "next-hop", "&s", &nextHop) != 0) {
          entry["next_hop"] = nextHop;
        }
        if (g_variant_lookup(route.get(), "metric", "u", &metric) != 0) {
          entry["metric"] = metric;
        }
        out.push_back(std::move(entry));
      }
      return out;
    }

    int fail(const char* name) {
      std::println("{}", nlohmann::json{{"error", name}}.dump());
      return 1;
    }

    std::vector<Route> readRoutes(const nlohmann::json& root, const char* key) {
      std::vector<Route> out;
      if (const auto list = root.find(key); list != root.end() && list->is_array()) {
        for (const auto& entry : *list) {
          if (entry.is_object() && entry.contains("address")) {
            out.push_back({
                .address = entry.value("address", std::string{}),
                .prefix = entry.value("prefix", 0U),
                .nextHop = entry.value("next_hop", std::string{}),
                .metric = entry.value("metric", std::int64_t{-1}),
            });
          }
        }
      }
      return out;
    }

    // A profile's UUID and nothing else: it becomes a directory name that is later deleted.
    bool isUuid(std::string_view text) {
      return text.size() == 36
          && std::ranges::all_of(text, [](unsigned char c) { return std::isxdigit(c) != 0 || c == '-'; });
    }

    // NetworkManager's importer does not sync what it writes, and the certificates are then only here.
    bool syncImported(const std::filesystem::path& directory) {
      std::error_code error;
      for (std::filesystem::recursive_directory_iterator it(directory, error), end; !error && it != end;
           it.increment(error)) {
        if (!it->is_symlink(error) && !andromeda::syncPublishedPath(it->path())) {
          return false;
        }
      }
      return !error && andromeda::syncPublishedPath(directory)
          && andromeda::syncPublishedPath(directory.parent_path());
    }

    std::expected<Profile, Error> run(openvpn_config::Config config, const std::filesystem::path& directory) {
      const std::filesystem::path input = directory / kInputFile;
      const bool written = andromeda::writeFileReplacing(input, config.text, 0600, 0700)
          && (config.pkcs12.empty()
              || andromeda::writeFileReplacing(
                  directory / openvpn_config::kPkcs12File, config.pkcs12,
                  {.fileMode = 0600, .dirMode = 0700, .synced = true}
              ));
      util::secureWipe(config.text);
      util::secureWipe(config.pkcs12);
      util::secureWipe(config.password);
      std::expected<Profile, Error> result = std::unexpected(Error::Failed);
      if (written) {
        process::RunOptions options;
        options.timeout = kTimeout;
        options.maxOutputBytes = kMaxOutputBytes;
        // The importer writes the certificates below XDG_DATA_HOME, all under one shared name per file name.
        options.env = {{.name = "XDG_DATA_HOME", .value = directory.string()}};
        process::RunResult helper = process::runSync({"/proc/self/exe", kHelperMode, directory.string()}, options);
        if (!helper.timedOut && !helper.out.empty()) {
          result = parseHelperOutput(helper.out);
        }
        util::secureWipe(helper.out);
      }
      std::error_code ignored;
      std::filesystem::remove(input, ignored);
      if (result.has_value() && !syncImported(directory)) {
        result = std::unexpected(Error::Failed);
      }
      if (!result.has_value()) {
        std::filesystem::remove_all(directory, ignored);
      }
      return result;
    }

  } // namespace

  std::filesystem::path storeDirectory() {
    const std::string data = xdg::dataHome();
    return data.empty() ? std::filesystem::path{} : std::filesystem::path(data) / "andromeda" / "vpn";
  }

  std::filesystem::path storedDirectory(std::string_view uuid) {
    const std::filesystem::path store = storeDirectory();
    return store.empty() || !isUuid(uuid) ? std::filesystem::path{} : store / uuid;
  }

  void removeStored(std::string_view uuid) {
    const std::filesystem::path directory = storedDirectory(uuid);
    if (directory.empty()) {
      return;
    }
    // A note still on its way to the disk would bring the folder back.
    vpn_notes::write(uuid, {});
    std::error_code error;
    std::filesystem::remove_all(directory, error);
    if (error) {
      kLog.warn("certificates of a removed vpn stay: {}", error.message());
    }
  }

  void start(const openvpn_config::Config& config, const std::string& uuid, Done done) {
    const std::filesystem::path directory = storedDirectory(uuid);
    if (directory.empty()) {
      done(std::unexpected(Error::Failed));
      return;
    }
    static const auto kAlways = std::make_shared<int>(0);
    BlockingPool::instance().run<std::expected<Profile, Error>>(
        kAlways, [config, directory] { return run(config, directory); }, std::move(done)
    );
  }

  std::expected<Profile, Error> parseHelperOutput(std::string_view text) {
    const nlohmann::json root = nlohmann::json::parse(text, nullptr, false);
    if (!root.is_object()) {
      return std::unexpected(Error::Failed);
    }
    if (const auto error = root.find("error"); error != root.end()) {
      return std::unexpected(*error == "no-plugin" ? Error::NoPlugin : Error::Refused);
    }
    try {
      return Profile{
          .data = root.at("data").get<std::map<std::string, std::string>>(),
          .secrets = root.at("secrets").get<std::map<std::string, std::string>>(),
          .routes4 = readRoutes(root, "routes4"),
          .routes6 = readRoutes(root, "routes6"),
      };
    } catch (const nlohmann::json::exception&) {
      return std::unexpected(Error::Failed);
    }
  }

  int helperMain(const std::filesystem::path& directory) {
    Libnm nm;
    if (!nm.load()) {
      return fail("no-plugin");
    }
    gpointer info = nm.findByService(nm.listPlugins(), "org.freedesktop.NetworkManager.openvpn");
    gpointer plugin = info != nullptr ? nm.loadEditorPlugin(info, nullptr) : nullptr;
    if (plugin == nullptr) {
      return fail("no-plugin");
    }
    // The error text can repeat a line of the file, so it goes nowhere.
    gpointer connection = nm.import(plugin, (directory / kInputFile).c_str(), nullptr);
    if (connection == nullptr) {
      return fail("refused");
    }
    GVariant* settings = nm.toDbus(connection, 0);
    GVariant* vpn = settings != nullptr ? g_variant_lookup_value(settings, "vpn", G_VARIANT_TYPE_VARDICT) : nullptr;
    if (vpn == nullptr) {
      return fail("refused");
    }
    const nlohmann::json out = {
        {"data", strings(vpn, "data")},
        {"secrets", strings(vpn, "secrets")},
        {"routes4", routes(settings, "ipv4")},
        {"routes6", routes(settings, "ipv6")},
    };
    std::println("{}", out.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace));
    return 0;
  }

} // namespace openvpn_import
