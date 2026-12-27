// The control transport on Linux: org.andromeda.Terminal1 on the session bus, a typed face over controlCall().
#include "core/log.h"
#include "terminal_app.h"
#include "terminal_control.h"

#include "dbus/session_bus.h"

#include <nlohmann/json.hpp>
#include <sdbus-c++/sdbus-c++.h>

namespace term {

  namespace {
    constexpr Logger kLog("terminal-control");


    using Entry = std::map<std::string, sdbus::Variant>;

    // The D-Bus types of the control records: ids are t, other numbers u, lists of ids at.
    sdbus::Variant toVariant(const std::string& key, const nlohmann::json& value) {
      if (value.is_boolean()) {
        return sdbus::Variant{value.get<bool>()};
      }
      if (value.is_number()) {
        return key == "id" ? sdbus::Variant{value.get<std::uint64_t>()} : sdbus::Variant{value.get<std::uint32_t>()};
      }
      if (value.is_array()) {
        return sdbus::Variant{value.get<std::vector<std::uint64_t>>()};
      }
      return sdbus::Variant{value.get<std::string>()};
    }

    nlohmann::json toJson(const sdbus::Variant& value) {
      const std::string type = value.peekValueType();
      if (type == "t") {
        return value.get<std::uint64_t>();
      }
      if (type == "u") {
        return value.get<std::uint32_t>();
      }
      if (type == "b") {
        return value.get<bool>();
      }
      if (type == "at") {
        return value.get<std::vector<std::uint64_t>>();
      }
      if (type == "as") {
        return value.get<std::vector<std::string>>();
      }
      if (type == "s") {
        return value.get<std::string>();
      }
      throw control::Error(control::kInvalidArgs, "unsupported type " + type);
    }

    std::vector<Entry> toEntries(const nlohmann::json& records) {
      std::vector<Entry> out;
      for (const auto& record : records) {
        Entry entry;
        for (const auto& [key, value] : record.items()) {
          entry.emplace(key, toVariant(key, value));
        }
        out.push_back(std::move(entry));
      }
      return out;
    }

    nlohmann::json toJson(const Entry& entry) {
      nlohmann::json out = nlohmann::json::object();
      for (const auto& [key, value] : entry) {
        out[key] = toJson(value);
      }
      return out;
    }

    class DbusServer final : public control::Server {
    public:
      explicit DbusServer(std::unique_ptr<sdbus::IObject> object) : m_object(std::move(object)) {}
      void emitSignal(const char* name) override {
        // A window closing after the bus died (the app then quits) still emits: the send fails, nobody listens.
        try {
          auto signal = m_object->createSignal(sdbus::InterfaceName{control::kInterface}, sdbus::SignalName{name});
          m_object->emitSignal(signal);
        } catch (const sdbus::Error& error) {
          kLog.warn("{}: {}", name, error.getMessage());
        }
      }

    private:
      std::unique_ptr<sdbus::IObject> m_object;
    };

  } // namespace

  void TerminalApp::exportControl(SessionBus* bus) {
    if (bus == nullptr) {
      return;
    }
    // Answers once the app is up; a control::Error becomes the D-Bus error of the same name.
    const auto answer = [this]<typename... Out>(sdbus::Result<Out...>&& result, auto call) {
      auto reply = std::make_shared<sdbus::Result<Out...>>(std::move(result));
      whenStarted([reply, call = std::move(call)] {
        // Whoever asked can be gone, and so can the bus.
        try {
          try {
            if constexpr (sizeof...(Out) == 0) {
              call();
              reply->returnResults();
            } else {
              reply->returnResults(call());
            }
          } catch (const control::Error& e) {
            reply->returnError(sdbus::Error(sdbus::Error::Name{e.name}, e.what()));
          }
        } catch (const sdbus::Error& e) {
          kLog.warn("a control call could not be answered: {}", e.what());
        }
      });
    };
    using Entries = sdbus::Result<std::vector<Entry>>;
    auto object = sdbus::createObject(bus->connection(), sdbus::ObjectPath{control::kPath});
    object
        ->addVTable(
            sdbus::registerMethod("ListSessions")
                .withOutputParamNames("sessions")
                .implementedAs([this, answer](Entries&& result) {
                  answer(std::move(result), [this] {
                    return toEntries(controlCall("ListSessions", nlohmann::json::array()));
                  });
                }),
            sdbus::registerMethod("ListWorkspaces")
                .withOutputParamNames("workspaces")
                .implementedAs([this, answer](Entries&& result) {
                  answer(std::move(result), [this] {
                    return toEntries(controlCall("ListWorkspaces", nlohmann::json::array()));
                  });
                }),
            sdbus::registerMethod("Open")
                .withInputParamNames("options")
                .withOutputParamNames("id")
                .implementedAs([this, answer](sdbus::Result<std::uint64_t>&& result, const Entry& options) {
                  answer(std::move(result), [this, options] {
                    return controlCall("Open", nlohmann::json::array({toJson(options)})).get<std::uint64_t>();
                  });
                }),
            sdbus::registerMethod("SendText")
                .withInputParamNames("id", "text", "paste")
                .implementedAs([this, answer](
                                   sdbus::Result<>&& result, std::uint64_t id, const std::string& text, bool paste
                               ) {
                  answer(std::move(result), [this, id, text, paste] { controlCall("SendText", {id, text, paste}); });
                }),
            sdbus::registerMethod("GetText")
                .withInputParamNames("id", "extent")
                .withOutputParamNames("text")
                .implementedAs([this, answer](
                                   sdbus::Result<std::string>&& result, std::uint64_t id, const std::string& extent
                               ) {
                  answer(std::move(result), [this, id, extent] {
                    return controlCall("GetText", {id, extent}).get<std::string>();
                  });
                }),
            sdbus::registerMethod("Focus").withInputParamNames("id").implementedAs(
                [this, answer](sdbus::Result<>&& result, std::uint64_t id) {
                  answer(std::move(result), [this, id] { controlCall("Focus", {id}); });
                }
            ),
            sdbus::registerMethod("Close").withInputParamNames("id").implementedAs(
                [this, answer](sdbus::Result<>&& result, std::uint64_t id) {
                  answer(std::move(result), [this, id] { controlCall("Close", {id}); });
                }
            ),
            sdbus::registerMethod("Rename")
                .withInputParamNames("id", "name")
                .implementedAs([this, answer](sdbus::Result<>&& result, std::uint64_t id, const std::string& name) {
                  answer(std::move(result), [this, id, name] { controlCall("Rename", {id, name}); });
                }),
            sdbus::registerSignal("SessionsChanged"), sdbus::registerSignal("WorkspacesChanged"))
        .forInterface(control::kInterface);
    m_control = std::make_unique<DbusServer>(std::move(object));
  }

  nlohmann::json control::call(const std::string& method, const nlohmann::json& args) {
    try {
      auto bus = sdbus::createSessionBusConnection();
      auto proxy = sdbus::createProxy(*bus, sdbus::ServiceName{kService}, sdbus::ObjectPath{kPath});
      if (method == "ListSessions" || method == "ListWorkspaces") {
        std::vector<Entry> entries;
        proxy->callMethod(method).onInterface(kInterface).storeResultsTo(entries);
        nlohmann::json out = nlohmann::json::array();
        for (const Entry& entry : entries) {
          out.push_back(toJson(entry));
        }
        return out;
      }
      if (method == "Open") {
        Entry options;
        for (const auto& [key, value] : args.at(0).items()) {
          if (value.is_array()) {
            options.emplace(key, sdbus::Variant{value.get<std::vector<std::string>>()});
          } else {
            options.emplace(key, toVariant(key, value));
          }
        }
        std::uint64_t id = 0;
        proxy->callMethod(method).onInterface(kInterface).withArguments(options).storeResultsTo(id);
        return id;
      }
      const auto id = args.at(0).get<std::uint64_t>();
      if (method == "SendText") {
        proxy->callMethod(method).onInterface(kInterface).withArguments(id, args.at(1).get<std::string>(), args.at(2).get<bool>());
      } else if (method == "GetText") {
        std::string text;
        proxy->callMethod(method).onInterface(kInterface).withArguments(id, args.at(1).get<std::string>()).storeResultsTo(text);
        return text;
      } else if (method == "Rename") {
        proxy->callMethod(method).onInterface(kInterface).withArguments(id, args.at(1).get<std::string>());
      } else {
        proxy->callMethod(method).onInterface(kInterface).withArguments(id);
      }
      return nullptr;
    } catch (const sdbus::Error& e) {
      throw Error(e.getName(), e.getMessage());
    }
  }

} // namespace term
