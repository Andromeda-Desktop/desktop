#include "picker_portal.h"

#include "core/deferred_call.h"
#include "core/log.h"
#include "dbus/caller.h"
#include "dbus/session_bus.h"
#include "protocols/bus_names.h"

#include <algorithm>
#include <exception>
#include <fnmatch.h>
#include <gio/gio.h>
#include <glib.h>
#include <sdbus-c++/sdbus-c++.h>
#include <string_view>

namespace {
  constexpr Logger kLog("picker");
  const sdbus::ServiceName kBusName{"org.freedesktop.impl.portal.desktop.andromeda.Files"};
  const sdbus::ObjectPath kObjectPath{"/org/freedesktop/portal/desktop"};
  constexpr auto kInterface = "org.freedesktop.impl.portal.FileChooser";
  constexpr auto kRequestInterface = "org.freedesktop.impl.portal.Request";

  using Options = std::map<std::string, sdbus::Variant>;
  using Pattern = sdbus::Struct<std::uint32_t, std::string>;
  using FilterStruct = sdbus::Struct<std::string, std::vector<Pattern>>;
  using ChoiceOption = sdbus::Struct<std::string, std::string>;
  using ChoiceStruct = sdbus::Struct<std::string, std::string, std::vector<ChoiceOption>, std::string>;

  // Portal byte strings carry a trailing NUL.
  std::filesystem::path fromBytes(const std::vector<std::uint8_t>& bytes) {
    std::string out(bytes.begin(), bytes.end());
    while (!out.empty() && out.back() == '\0') {
      out.pop_back();
    }
    return out;
  }

  std::string unmarkedLabel(std::string_view label) {
    std::string text;
    text.reserve(label.size());
    for (std::size_t i = 0; i < label.size(); ++i) {
      if (label[i] != '_') {
        text.push_back(label[i]);
      } else if (i + 1 < label.size() && label[i + 1] == '_') {
        text.push_back('_');
        ++i;
      }
    }
    return text;
  }

  template <typename T> std::optional<T> option(const Options& options, const char* key) {
    const auto it = options.find(key);
    if (it == options.end()) {
      return std::nullopt;
    }
    try {
      return it->second.get<T>();
    } catch (const sdbus::Error& e) {
      kLog.warn("option {} has the wrong type: {}", key, e.what());
      return std::nullopt;
    }
  }

  PickerPortal::Filter toFilter(const FilterStruct& in) {
    PickerPortal::Filter out{.name = std::get<0>(in), .patterns = {}};
    for (const Pattern& p : std::get<1>(in)) {
      out.patterns.emplace_back(std::get<0>(p), std::get<1>(p));
    }
    return out;
  }

  FilterStruct toStruct(const PickerPortal::Filter& in) {
    std::vector<Pattern> patterns;
    for (const auto& [kind, pattern] : in.patterns) {
      patterns.emplace_back(kind, pattern);
    }
    return {in.name, patterns};
  }
} // namespace

struct PickerPortal::Pending {
  Request request;
  std::string owner;
  std::optional<sdbus::Result<std::uint32_t, Options>> result;
  std::unique_ptr<sdbus::IObject> requestObject;
};

PickerPortal::PickerPortal(SessionBus& bus, RequestHandler onRequest, CloseHandler onClose)
    : m_bus(bus), m_onRequest(std::move(onRequest)), m_onClose(std::move(onClose)) {
  m_object = sdbus::createObject(m_bus.connection(), kObjectPath);
  m_frontendOwner = NameOwnerWatch::changes(
      m_bus.connection(), busname::kPortalFrontend,
      [this](const std::string&, const std::string& previous, const std::string&) {
        if (previous.empty())
          return;
        for (const auto& [id, pending] : m_pending) {
          if (pending->owner == previous)
            (void)finish(id, {.response = 2}, true);
        }
      });
  const auto handler = [this](Request::Kind kind) {
    return [this, kind](sdbus::Result<std::uint32_t, Options>&& result, sdbus::ObjectPath handle, std::string appId,
                        std::string parent, std::string title, Options options) {
      std::string owner = requirePortalFrontendOwner(m_bus.connection());
      if (std::ranges::any_of(m_pending, [&](const auto& item) { return item.second->request.handle == handle; })) {
        result.returnResults(std::uint32_t{2}, Options{});
        return;
      }
      auto pending = std::make_unique<Pending>();
      pending->owner = std::move(owner);
      Request& r = pending->request;
      r.kind = kind;
      r.handle = handle;
      r.appId = std::move(appId);
      r.parentWindow = std::move(parent);
      r.title = std::move(title);
      r.acceptLabel = unmarkedLabel(option<std::string>(options, "accept_label").value_or(""));
      r.multiple = kind == Request::Kind::Open && option<bool>(options, "multiple").value_or(false);
      r.directory = option<bool>(options, "directory").value_or(false) || kind == Request::Kind::SaveFiles;
      for (const FilterStruct& f : option<std::vector<FilterStruct>>(options, "filters").value_or(std::vector<FilterStruct>{})) {
        r.filters.push_back(toFilter(f));
      }
      if (const auto current = option<FilterStruct>(options, "current_filter")) {
        const Filter wanted = toFilter(*current);
        std::size_t i = 0;
        for (; i < r.filters.size(); ++i) {
          if (r.filters[i].name == wanted.name) {
            break;
          }
        }
        if (i == r.filters.size()) {
          r.filters.push_back(wanted);
        }
        r.currentFilter = i;
      }
      r.currentName = option<std::string>(options, "current_name").value_or("");
      r.currentFolder = fromBytes(option<std::vector<std::uint8_t>>(options, "current_folder").value_or(std::vector<std::uint8_t>{}));
      r.currentFile = fromBytes(option<std::vector<std::uint8_t>>(options, "current_file").value_or(std::vector<std::uint8_t>{}));
      for (const auto& bytes : option<std::vector<std::vector<std::uint8_t>>>(options, "files").value_or(std::vector<std::vector<std::uint8_t>>{})) {
        r.files.push_back(fromBytes(bytes));
      }
      for (const ChoiceStruct& c : option<std::vector<ChoiceStruct>>(options, "choices").value_or(std::vector<ChoiceStruct>{})) {
        Choice choice{.id = c.get<0>(), .label = c.get<1>(), .options = {}, .value = c.get<3>()};
        for (const ChoiceOption& o : c.get<2>()) {
          choice.options.emplace_back(o.get<0>(), o.get<1>());
        }
        if (choice.value.empty()) {
          choice.value = choice.options.empty() ? "false" : choice.options.front().first;
        }
        r.choices.push_back(std::move(choice));
      }
      if (r.currentName.empty() && !r.currentFile.empty()) {
        r.currentName = r.currentFile.filename().string();
      }
      if (r.currentFolder.empty() && !r.currentFile.empty()) {
        r.currentFolder = r.currentFile.parent_path();
      }

      const std::uint64_t id = m_nextId++;
      pending->result = std::move(result);
      pending->requestObject = sdbus::createObject(m_bus.connection(), handle);
      pending->requestObject
          ->addVTable(sdbus::registerMethod("Close").implementedAs([this, id] {
            const std::string closer = requirePortalFrontendOwner(m_bus.connection());
            const auto it = m_pending.find(id);
            if (it != m_pending.end() && it->second->owner == closer)
              (void)finish(id, {.response = 2}, true);
          }))
          .forInterface(kRequestInterface);
      const Request copy = r;
      m_pending.emplace(id, std::move(pending));
      kLog.info("{} from {} (multiple={}, directory={}, {} filters)",
                kind == Request::Kind::Open ? "OpenFile" : kind == Request::Kind::Save ? "SaveFile" : "SaveFiles",
                copy.appId.empty() ? "?" : copy.appId, copy.multiple, copy.directory, copy.filters.size());
      try {
        m_onRequest(id, copy);
      } catch (const std::exception& e) {
        kLog.warn("picker {} could not open: {}", id, e.what());
        (void)finish(id, {.response = 2}, true);
      }
    };
  };
  m_object
      ->addVTable(
          sdbus::registerMethod("OpenFile")
              .withInputParamNames("handle", "app_id", "parent_window", "title", "options")
              .withOutputParamNames("response", "results")
              .implementedAs(handler(Request::Kind::Open)),
          sdbus::registerMethod("SaveFile")
              .withInputParamNames("handle", "app_id", "parent_window", "title", "options")
              .withOutputParamNames("response", "results")
              .implementedAs(handler(Request::Kind::Save)),
          sdbus::registerMethod("SaveFiles")
              .withInputParamNames("handle", "app_id", "parent_window", "title", "options")
              .withOutputParamNames("response", "results")
              .implementedAs(handler(Request::Kind::SaveFiles))
      )
      .forInterface(kInterface);
}

void PickerPortal::claim() { m_bus.connection().requestName(kBusName); }

PickerPortal::~PickerPortal() {
  for (auto& [id, pending] : m_pending) {
    if (pending->result) {
      // At exit the bus may be closed already; a destructor must not throw (std::terminate).
      try {
        pending->result->returnResults(std::uint32_t{2}, Options{});
      } catch (const sdbus::Error& e) {
        kLog.debug("picker {} not answered at exit: {}", id, e.getMessage());
      }
    }
  }
}

bool PickerPortal::answer(std::uint64_t id, const Answer& answer) { return finish(id, answer, false); }

bool PickerPortal::finish(std::uint64_t id, const Answer& answer, bool retireWindow) {
  const auto it = m_pending.find(id);
  if (it == m_pending.end() || !it->second->result)
    return false;
  auto& pending = it->second;
  auto reply = std::move(*pending->result);
  pending->result.reset();
  // Close owns its request object until returning. Retire interaction immediately, independent of surface teardown.
  DeferredCall::callLaterIfAlive(m_alive, [this, id] { m_pending.erase(id); });
  if (retireWindow && m_onClose)
    m_onClose(id);
  Options results;
  if (answer.response == 0) {
    results["uris"] = sdbus::Variant(answer.uris);
    if (answer.filter.has_value() && *answer.filter < pending->request.filters.size()) {
      results["current_filter"] = sdbus::Variant(toStruct(pending->request.filters[*answer.filter]));
    }
    if (!answer.choices.empty()) {
      std::vector<ChoiceOption> chosen;
      for (const Choice& c : answer.choices) {
        chosen.emplace_back(c.id, c.value);
      }
      results["choices"] = sdbus::Variant(chosen);
    }
  }
  kLog.info("answer {} with {} uris", answer.response, answer.uris.size());
  try {
    reply.returnResults(answer.response, results);
    return true;
  } catch (const sdbus::Error& e) {
    kLog.debug("picker {} could not reply: {}", id, e.getMessage());
    return false;
  }
}

bool PickerPortal::matches(const Filter& filter, const std::string& name, const std::string& contentType) {
  for (const auto& [kind, pattern] : filter.patterns) {
    if (kind == 0) {
      gchar* lowerName = g_utf8_strdown(name.c_str(), -1);
      gchar* lowerPattern = g_utf8_strdown(pattern.c_str(), -1);
      // fnmatch, not g_pattern_match_simple: Chromium and Firefox send bracket classes such as "*.[pP][nN][gG]".
      const bool hit = ::fnmatch(lowerPattern, lowerName, 0) == 0;
      g_free(lowerName);
      g_free(lowerPattern);
      if (hit) {
        return true;
      }
    } else if (kind == 1 && !contentType.empty() && g_content_type_is_a(contentType.c_str(), pattern.c_str()) != 0) {
      return true;
    }
  }
  return false;
}
