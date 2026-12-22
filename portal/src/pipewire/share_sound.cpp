#include "pipewire/share_sound.h"

#include "core/deferred_call.h"
#include "dbus/systemd/systemd_unit_name.h"
#include "pipewire/sound_routes.h"

#include <array>
#include <cerrno>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <pipewire/client.h>
#include <pipewire/context.h>
#include <pipewire/core.h>
#include <pipewire/keys.h>
#include <pipewire/link.h>
#include <pipewire/node.h>
#include <pipewire/port.h>
#include <pipewire/properties.h>
#include <pipewire/proxy.h>
#include <spa/utils/result.h>
#include <string_view>

namespace xdpu {

  namespace {

    std::string_view property(const spa_dict* props, const char* key) {
      const char* value = props == nullptr ? nullptr : spa_dict_lookup(props, key);
      return value == nullptr ? std::string_view{} : std::string_view{value};
    }

    uint32_t idProperty(const spa_dict* props, const char* key) {
      const std::string_view text = property(props, key);
      uint32_t id = PW_ID_ANY;
      std::from_chars(text.data(), text.data() + text.size(), id);
      return id;
    }

    // The id xdg-desktop-portal gives a host app: the one its systemd unit carries.
    std::string appIdOfProcess(const std::string& pid) {
      if (pid.empty() || pid.find_first_not_of("0123456789") != std::string::npos) {
        return {};
      }
      std::ifstream file("/proc/" + pid + "/cgroup");
      std::string line;
      std::getline(file, line);
      return appIdFromUnit(std::string_view(line).substr(line.rfind('/') + 1));
    }

    SoundNode::Role roleOf(const spa_dict* props) {
      // Filters and loopbacks play what an app stream already plays; a level meter is no microphone.
      if (!property(props, PW_KEY_NODE_LINK_GROUP).empty() || property(props, PW_KEY_MEDIA_ROLE) == "DSP"
          || property(props, PW_KEY_STREAM_MONITOR) == "true" || property(props, PW_KEY_STREAM_CAPTURE_SINK) == "true") {
        return SoundNode::Role::Other;
      }
      const std::string_view mediaClass = property(props, PW_KEY_MEDIA_CLASS);
      return mediaClass == "Stream/Output/Audio" ? SoundNode::Role::Playback
          : mediaClass == "Stream/Input/Audio"   ? SoundNode::Role::Microphone
                                                 : SoundNode::Role::Other;
    }

  } // namespace

  struct ShareSound::Impl {
    struct Process {
      std::string id;
      std::string appId;

      void set(std::string_view pid) {
        if (pid != id) {
          id = pid;
          appId = appIdOfProcess(id);
        }
      }
    };

    struct Client {
      std::string sandboxedAppId;
      Process process;
    };

    struct Bound {
      Impl& owner;
      uint32_t id;
      pw_proxy* proxy;
      spa_hook listener = {};

      Bound(Impl& owner, uint32_t id, pw_proxy* proxy) : owner(owner), id(id), proxy(proxy) {}
      ~Bound() {
        spa_hook_remove(&listener);
        pw_proxy_destroy(proxy);
      }
      Bound(const Bound&) = delete;
      Bound& operator=(const Bound&) = delete;
    };

    struct NodeEntry {
      SoundNode node;
      uint32_t client = PW_ID_ANY;
      Process process;
    };

    struct PortEntry {
      uint32_t node = PW_ID_ANY;
      bool input = false;
      std::string channel;
    };

    pw_context* context = nullptr;
    pw_core* core = nullptr;
    pw_registry* registry = nullptr;
    spa_hook coreListener = {};
    spa_hook registryListener = {};
    int pendingSync = -1;
    std::map<std::string, int> holds;
    std::map<uint32_t, std::unique_ptr<Bound>> bound;
    std::map<uint32_t, Client> clients;
    std::map<uint32_t, NodeEntry> nodes;
    std::map<uint32_t, PortEntry> ports;
    std::map<SoundLink, pw_proxy*> links;
    std::shared_ptr<int> alive = std::make_shared<int>(0);

    explicit Impl(pw_context* context) : context(context) {}
    ~Impl() { disconnect(); }

    void connect() {
      if (core != nullptr || context == nullptr) {
        return;
      }
      core = pw_context_connect(context, nullptr, 0);
      if (core == nullptr) {
        std::fprintf(stderr, "share-sound: unable to connect to PipeWire: %s\n", std::strerror(errno));
        return;
      }
      static constexpr pw_core_events kCoreEvents = {
          .version = PW_VERSION_CORE_EVENTS,
          .done = [](void* data, uint32_t id, int seq) { static_cast<Impl*>(data)->synced(id, seq); },
          .error = [](void* data, uint32_t id, int, int res, const char* message
                   ) { static_cast<Impl*>(data)->failed(id, res, message); },
      };
      pw_core_add_listener(core, &coreListener, &kCoreEvents, this);
      registry = pw_core_get_registry(core, PW_VERSION_REGISTRY, 0);
      static constexpr pw_registry_events kRegistryEvents = {
          .version = PW_VERSION_REGISTRY_EVENTS,
          .global = [](void* data, uint32_t id, uint32_t, const char* type, uint32_t, const spa_dict* props
                    ) { static_cast<Impl*>(data)->added(id, type, props); },
          .global_remove = [](void* data, uint32_t id) { static_cast<Impl*>(data)->removed(id); },
      };
      pw_registry_add_listener(registry, &registryListener, &kRegistryEvents, this);
    }

    void disconnect() {
      if (core == nullptr) {
        return;
      }
      for (const auto& entry : links) {
        pw_proxy_destroy(entry.second);
      }
      links.clear();
      bound.clear();
      nodes.clear();
      ports.clear();
      clients.clear();
      spa_hook_remove(&registryListener);
      pw_proxy_destroy(reinterpret_cast<pw_proxy*>(registry));
      registry = nullptr;
      spa_hook_remove(&coreListener);
      pw_core_disconnect(core);
      core = nullptr;
      pendingSync = -1;
    }

    // Routes follow once the server has answered everything asked so far, so a new node has its properties and ports.
    void changed() { pendingSync = pw_core_sync(core, PW_ID_CORE, 0); }

    void synced(uint32_t id, int seq) {
      if (id == PW_ID_CORE && seq == pendingSync) {
        pendingSync = -1;
        route();
      }
    }

    void failed(uint32_t id, int res, const char* message) {
      if (id != PW_ID_CORE || res != -EPIPE) {
        // A link whose port went away between the snapshot and the request; the port's removal drops it.
        std::fprintf(stderr, "share-sound: %s\n", message);
        return;
      }
      // PipeWire went away. The core is emitting this event, so it is replaced after the call returns. The stream of
      // the same share ends with it, and a new share connects again.
      DeferredCall::callLaterIfAlive(alive, [this] { disconnect(); });
    }

    void added(uint32_t id, std::string_view type, const spa_dict* props) {
      if (type == PW_TYPE_INTERFACE_Port) {
        if (property(props, PW_KEY_PORT_MONITOR) == "true") {
          return;
        }
        ports[id] = {.node = idProperty(props, PW_KEY_NODE_ID),
                     .input = property(props, PW_KEY_PORT_DIRECTION) == "in",
                     .channel = std::string(property(props, PW_KEY_AUDIO_CHANNEL))};
        changed();
      } else if (type == PW_TYPE_INTERFACE_Client) {
        static constexpr pw_client_events kClientEvents = {
            .version = PW_VERSION_CLIENT_EVENTS,
            .info = [](void* data, const pw_client_info* info) {
              const auto& self = *static_cast<Bound*>(data);
              Client& client = self.owner.clients[self.id];
              client.sandboxedAppId = property(info->props, "pipewire.access.portal.app_id");
              client.process.set(property(info->props, PW_KEY_APP_PROCESS_ID));
              self.owner.changed();
            },
        };
        if (Bound* client = bind(id, PW_TYPE_INTERFACE_Client, PW_VERSION_CLIENT)) {
          pw_client_add_listener(reinterpret_cast<pw_client*>(client->proxy), &client->listener, &kClientEvents, client);
        }
      } else if (type == PW_TYPE_INTERFACE_Node && roleOf(props) != SoundNode::Role::Other) {
        static constexpr pw_node_events kNodeEvents = {
            .version = PW_VERSION_NODE_EVENTS,
            .info = [](void* data, const pw_node_info* info) {
              const auto& self = *static_cast<Bound*>(data);
              if ((info->change_mask & PW_NODE_CHANGE_MASK_PROPS) != 0) {
                self.owner.described(self.id, info->props);
              }
            },
        };
        if (Bound* node = bind(id, PW_TYPE_INTERFACE_Node, PW_VERSION_NODE)) {
          pw_node_add_listener(reinterpret_cast<pw_node*>(node->proxy), &node->listener, &kNodeEvents, node);
        }
      }
    }

    Bound* bind(uint32_t id, const char* type, uint32_t version) {
      auto* proxy = static_cast<pw_proxy*>(pw_registry_bind(registry, id, type, version, 0));
      if (proxy == nullptr) {
        return nullptr;
      }
      return (bound[id] = std::make_unique<Bound>(*this, id, proxy)).get();
    }

    void described(uint32_t id, const spa_dict* props) {
      NodeEntry& entry = nodes[id];
      entry.process.set(property(props, PW_KEY_APP_PROCESS_ID));
      entry.client = idProperty(props, PW_KEY_CLIENT_ID);
      entry.node.id = id;
      entry.node.role = roleOf(props);
      if (const std::string_view name = property(props, PW_KEY_MEDIA_NAME); !name.empty()) {
        entry.node.names.emplace(name);
      }
      changed();
    }

    void removed(uint32_t id) {
      bound.erase(id);
      if (nodes.erase(id) + ports.erase(id) + clients.erase(id) > 0) {
        changed();
      }
    }

    void route() {
      std::vector<SoundNode> graph;
      for (const auto& [id, entry] : nodes) {
        SoundNode node = entry.node;
        const auto client = clients.find(entry.client);
        if (client != clients.end() && !client->second.sandboxedAppId.empty()) {
          // A sandbox has its own process numbers, so they name nothing here.
          node.appId = client->second.sandboxedAppId;
        } else {
          // PulseAudio streams name their process themselves; PipeWire's own leave it to the client.
          const Process& process =
              entry.process.id.empty() && client != clients.end() ? client->second.process : entry.process;
          node.processId = process.id;
          node.appId = process.appId;
        }
        for (const auto& [portId, port] : ports) {
          if (port.node == id && port.input == (node.role == SoundNode::Role::Microphone)) {
            node.ports.push_back({.id = portId, .channel = port.channel});
          }
        }
        graph.push_back(std::move(node));
      }
      std::set<std::string> apps;
      for (const auto& [app, count] : holds) {
        apps.insert(app);
      }
      const std::set<SoundLink> wanted = soundRoutes(graph, apps);
      std::erase_if(links, [&](const auto& entry) {
        if (wanted.contains(entry.first)) {
          return false;
        }
        pw_proxy_destroy(entry.second);
        return true;
      });
      for (const SoundLink& link : wanted) {
        if (!links.contains(link)) {
          create(link);
        }
      }
    }

    void create(const SoundLink& link) {
      const std::string output = std::to_string(link.first);
      const std::string input = std::to_string(link.second);
      // Passive: the link alone never keeps an app's playback running.
      const std::array items{
          spa_dict_item{PW_KEY_LINK_OUTPUT_PORT, output.c_str()},
          spa_dict_item{PW_KEY_LINK_INPUT_PORT, input.c_str()},
          spa_dict_item{PW_KEY_LINK_PASSIVE, "true"},
          spa_dict_item{PW_KEY_OBJECT_LINGER, "false"},
      };
      const spa_dict props = SPA_DICT_INIT(items.data(), static_cast<uint32_t>(items.size()));
      auto* proxy = static_cast<pw_proxy*>(
          pw_core_create_object(core, "link-factory", PW_TYPE_INTERFACE_Link, PW_VERSION_LINK, &props, 0)
      );
      if (proxy != nullptr) {
        links.emplace(link, proxy);
      }
    }

    void release(const std::string& appId) {
      const auto it = holds.find(appId);
      if (it == holds.end() || --it->second > 0) {
        return;
      }
      holds.erase(it);
      if (holds.empty()) {
        disconnect();
      } else if (core != nullptr) {
        route();
      }
    }
  };

  ShareSound::ShareSound(pw_context* context) : m_impl(std::make_shared<Impl>(context)) {}

  ShareSound::~ShareSound() { m_impl->disconnect(); }

  std::shared_ptr<void> ShareSound::hold(const std::string& appId) {
    ++m_impl->holds[appId];
    if (m_impl->core == nullptr) {
      m_impl->connect();
    } else {
      m_impl->changed();
    }
    return {m_impl.get(), [weak = std::weak_ptr(m_impl), appId](void*) {
              if (const auto impl = weak.lock()) {
                impl->release(appId);
              }
            }};
  }

} // namespace xdpu
