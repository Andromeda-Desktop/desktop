// The compositor as the portal sees it, without a renderer: one output, two windows, their captures in shared memory
// and the IPC socket. It is strict where the protocol is (one live frame per capture session), and stdin makes the
// events that are hard to time with a real compositor: see command().
#include "ext-foreign-toplevel-list-v1-server-protocol.h"
#include "ext-image-capture-source-v1-server-protocol.h"
#include "ext-image-copy-capture-v1-server-protocol.h"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <print>
#include <sstream>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <vector>
#include <wayland-server.h>

namespace {

  struct Session {
    std::string source;
    wl_resource* resource = nullptr;
    wl_resource* frame = nullptr;
    wl_resource* buffer = nullptr;
    bool wanted = false; // capture was requested, ready was not sent
  };

  struct IpcClient {
    int fd = -1;
    wl_event_source* source = nullptr;
    std::string input;
  };

  wl_display* display = nullptr;
  std::vector<std::unique_ptr<Session>> sessions;
  std::vector<wl_resource*> toplevels; // user data: the identifier
  std::vector<std::string> windows{"win-a", "win-b"};
  std::vector<std::unique_ptr<IpcClient>> ipcClients;
  int ipcListen = -1;
  wl_event_source* ipcListenSource = nullptr;
  std::string ipcPath;
  uint64_t commandSerial = 0;
  std::string commandData = R"("kind":"clear")";
  int width = 640;
  int height = 360;
  bool held = false;

  const char* text(void* data) { return static_cast<const std::string*>(data)->c_str(); }
  void destroyText(wl_resource* resource) { delete static_cast<std::string*>(wl_resource_get_user_data(resource)); }
  void destroyResource(wl_client*, wl_resource* resource) { wl_resource_destroy(resource); }

  // --- capture ---------------------------------------------------------------

  void finishFrame(Session& session) {
    if (!session.wanted || held || session.frame == nullptr || session.buffer == nullptr) {
      return;
    }
    session.wanted = false;
    wl_shm_buffer* shm = wl_shm_buffer_get(session.buffer);
    if (shm == nullptr || wl_shm_buffer_get_width(shm) != width || wl_shm_buffer_get_height(shm) != height) {
      std::println("frame of {} failed: old size", session.source);
      ext_image_copy_capture_frame_v1_send_failed(
          session.frame, EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_BUFFER_CONSTRAINTS
      );
      return;
    }
    wl_shm_buffer_begin_access(shm);
    auto* pixels = static_cast<uint8_t*>(wl_shm_buffer_get_data(shm));
    std::memset(pixels, 0x40, static_cast<size_t>(wl_shm_buffer_get_stride(shm)) * height);
    wl_shm_buffer_end_access(shm);
    ext_image_copy_capture_frame_v1_send_transform(session.frame, WL_OUTPUT_TRANSFORM_NORMAL);
    ext_image_copy_capture_frame_v1_send_presentation_time(session.frame, 0, 1, 0);
    ext_image_copy_capture_frame_v1_send_ready(session.frame);
  }

  Session* sessionOf(wl_resource* resource) { return static_cast<Session*>(wl_resource_get_user_data(resource)); }

  constexpr struct ext_image_copy_capture_frame_v1_interface kFrame = {
      .destroy = destroyResource,
      .attach_buffer =
          [](wl_client*, wl_resource* resource, wl_resource* buffer) {
            if (Session* session = sessionOf(resource)) {
              session->buffer = buffer;
            }
          },
      .damage_buffer = [](wl_client*, wl_resource*, int32_t, int32_t, int32_t, int32_t) {},
      .capture =
          [](wl_client*, wl_resource* resource) {
            if (Session* session = sessionOf(resource)) {
              session->wanted = true;
              std::println("frame of {} requested", session->source);
              finishFrame(*session);
            }
          },
  };

  void createFrame(wl_client* client, wl_resource* resource, uint32_t id) {
    Session* session = sessionOf(resource);
    if (session->frame != nullptr) {
      std::println("a second frame of {}", session->source);
      wl_resource_post_error(
          resource, EXT_IMAGE_COPY_CAPTURE_SESSION_V1_ERROR_DUPLICATE_FRAME, "the session already has a frame"
      );
      return;
    }
    session->frame = wl_resource_create(client, &ext_image_copy_capture_frame_v1_interface, 1, id);
    wl_resource_set_implementation(session->frame, &kFrame, session, [](wl_resource* frame) {
      if (Session* owner = sessionOf(frame)) {
        owner->frame = nullptr;
        owner->buffer = nullptr;
        owner->wanted = false;
      }
    });
  }

  constexpr struct ext_image_copy_capture_session_v1_interface kSession = {
      .create_frame = createFrame,
      .destroy = destroyResource,
  };

  void sendConstraints(const Session& session) {
    ext_image_copy_capture_session_v1_send_buffer_size(session.resource, width, height);
    ext_image_copy_capture_session_v1_send_shm_format(session.resource, WL_SHM_FORMAT_XRGB8888);
    ext_image_copy_capture_session_v1_send_done(session.resource);
  }

  constexpr struct ext_image_copy_capture_manager_v1_interface kCaptureManager = {
      .create_session =
          [](wl_client* client, wl_resource*, uint32_t id, wl_resource* source, uint32_t) {
            auto session = std::make_unique<Session>();
            session->source = text(wl_resource_get_user_data(source));
            session->resource = wl_resource_create(client, &ext_image_copy_capture_session_v1_interface, 1, id);
            wl_resource_set_implementation(session->resource, &kSession, session.get(), [](wl_resource* resource) {
              Session* ended = sessionOf(resource);
              std::println("capture of {} ended", ended->source);
              if (ended->frame != nullptr) {
                wl_resource_set_user_data(ended->frame, nullptr);
              }
              std::erase_if(sessions, [ended](const auto& candidate) { return candidate.get() == ended; });
            });
            std::println("capture of {} started", session->source);
            sendConstraints(*session);
            sessions.push_back(std::move(session));
          },
      .create_pointer_cursor_session =
          [](wl_client* client, wl_resource*, uint32_t, wl_resource*, wl_resource*) {
            wl_client_post_implementation_error(client, "no cursor sessions here");
          },
      .destroy = destroyResource,
  };

  constexpr struct ext_image_capture_source_v1_interface kSource = {.destroy = destroyResource};

  void createSource(wl_client* client, uint32_t id, const std::string& name) {
    wl_resource* source = wl_resource_create(client, &ext_image_capture_source_v1_interface, 1, id);
    wl_resource_set_implementation(source, &kSource, new std::string(name), destroyText);
  }

  constexpr struct ext_output_image_capture_source_manager_v1_interface kOutputSources = {
      .create_source = [](wl_client* client, wl_resource*, uint32_t id,
                          wl_resource*) { createSource(client, id, "FAKE-1"); },
      .destroy = destroyResource,
  };

  constexpr struct ext_foreign_toplevel_image_capture_source_manager_v1_interface kToplevelSources = {
      .create_source = [](wl_client* client, wl_resource*, uint32_t id, wl_resource* toplevel
                       ) { createSource(client, id, text(wl_resource_get_user_data(toplevel))); },
      .destroy = destroyResource,
  };

  // --- windows and the output ------------------------------------------------

  constexpr struct ext_foreign_toplevel_handle_v1_interface kToplevel = {.destroy = destroyResource};
  constexpr struct ext_foreign_toplevel_list_v1_interface kToplevelList = {
      .stop = [](wl_client*, wl_resource*) {},
      .destroy = destroyResource,
  };

  void announceWindows(wl_client* client, wl_resource* list) {
    for (const std::string& id : windows) {
      wl_resource* handle = wl_resource_create(client, &ext_foreign_toplevel_handle_v1_interface, 1, 0);
      wl_resource_set_implementation(handle, &kToplevel, new std::string(id), [](wl_resource* resource) {
        std::erase(toplevels, resource);
        destroyText(resource);
      });
      toplevels.push_back(handle);
      ext_foreign_toplevel_list_v1_send_toplevel(list, handle);
      ext_foreign_toplevel_handle_v1_send_identifier(handle, id.c_str());
      ext_foreign_toplevel_handle_v1_send_title(handle, id.c_str());
      ext_foreign_toplevel_handle_v1_send_app_id(handle, "org.andromeda.Fake");
      ext_foreign_toplevel_handle_v1_send_done(handle);
    }
  }

  void closeWindow(const std::string& id) {
    std::erase(windows, id);
    for (wl_resource* handle : std::vector(toplevels)) {
      if (id == text(wl_resource_get_user_data(handle))) {
        ext_foreign_toplevel_handle_v1_send_closed(handle);
      }
    }
    for (const auto& session : sessions) {
      if (session->source == id) {
        if (session->frame != nullptr) {
          session->wanted = false;
          ext_image_copy_capture_frame_v1_send_failed(
              session->frame, EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_STOPPED
          );
        }
        ext_image_copy_capture_session_v1_send_stopped(session->resource);
      }
    }
  }

  constexpr struct wl_output_interface kOutput = {.release = destroyResource};

  void announceOutput(wl_resource* output) {
    wl_output_send_geometry(output, 0, 0, 0, 0, WL_OUTPUT_SUBPIXEL_UNKNOWN, "fake", "fake", WL_OUTPUT_TRANSFORM_NORMAL);
    wl_output_send_mode(output, WL_OUTPUT_MODE_CURRENT, width, height, 60000);
    wl_output_send_scale(output, 1);
    wl_output_send_name(output, "FAKE-1");
    wl_output_send_description(output, "Fake output");
    wl_output_send_done(output);
  }

  template <auto& kInterface, auto& kImplementation, auto announce> void offer(int version) {
    wl_global_create(display, &kInterface, version, nullptr, [](wl_client* client, void*, uint32_t bound, uint32_t id) {
      wl_resource* resource = wl_resource_create(client, &kInterface, static_cast<int>(bound), id);
      wl_resource_set_implementation(resource, &kImplementation, nullptr, nullptr);
      announce(client, resource);
    });
  }
  constexpr auto kNothing = [](wl_client*, wl_resource*) {};

  // --- IPC -------------------------------------------------------------------

  void send(const IpcClient& client, const std::string& line) {
    (void)::send(client.fd, (line + "\n").data(), line.size() + 1, MSG_NOSIGNAL | MSG_DONTWAIT);
  }

  std::string commandEvent() {
    return R"({"event":"screencast","data":{"serial":)" + std::to_string(commandSerial) + "," + commandData + "}}";
  }

  void dropIpcClient(IpcClient* client) {
    wl_event_source_remove(client->source);
    close(client->fd);
    std::erase_if(ipcClients, [client](const auto& candidate) { return candidate.get() == client; });
  }

  int ipcReadable(int fd, uint32_t, void* data) {
    auto* client = static_cast<IpcClient*>(data);
    char bytes[4096];
    const ssize_t count = recv(fd, bytes, sizeof(bytes), MSG_DONTWAIT);
    if (count == 0 || (count < 0 && errno != EAGAIN && errno != EINTR)) {
      dropIpcClient(client);
      return 0;
    }
    client->input.append(bytes, static_cast<size_t>(std::max<ssize_t>(count, 0)));
    for (size_t end = client->input.find('\n'); end != std::string::npos; end = client->input.find('\n')) {
      const std::string line = client->input.substr(0, end);
      client->input.erase(0, end + 1);
      if (line.contains("subscribe")) {
        std::println("ipc subscribed");
        send(*client, R"({"event":"windows","data":[{"id":"win-a","active":true},{"id":"win-b"}]})");
        send(*client, R"({"event":"workspaces","data":[{"output":"FAKE-1","focused":true}]})");
        send(*client, commandEvent());
      } else if (line.contains("screencast-session")) {
        std::println("ipc sharing={}", line.contains("true"));
        send(*client, R"({"ok":null})");
      }
    }
    return 0;
  }

  void ipcUp() {
    sockaddr_un address{.sun_family = AF_UNIX, .sun_path = {}};
    ipcPath.copy(address.sun_path, sizeof(address.sun_path) - 1);
    unlink(ipcPath.c_str());
    ipcListen = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (bind(ipcListen, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 || listen(ipcListen, 8) != 0) {
      std::perror("ipc socket");
      std::exit(1);
    }
    ipcListenSource = wl_event_loop_add_fd(
        wl_display_get_event_loop(display), ipcListen, WL_EVENT_READABLE,
        [](int fd, uint32_t, void*) {
          auto client = std::make_unique<IpcClient>();
          client->fd = accept4(fd, nullptr, nullptr, SOCK_CLOEXEC);
          client->source = wl_event_loop_add_fd(
              wl_display_get_event_loop(display), client->fd, WL_EVENT_READABLE, ipcReadable, client.get()
          );
          ipcClients.push_back(std::move(client));
          return 0;
        },
        nullptr
    );
  }

  void ipcDown() {
    while (!ipcClients.empty()) {
      dropIpcClient(ipcClients.front().get());
    }
    if (ipcListen >= 0) {
      wl_event_source_remove(ipcListenSource);
      close(ipcListen);
      ipcListen = -1;
      unlink(ipcPath.c_str());
    }
  }

  // --- stdin -----------------------------------------------------------------

  // close WINDOW; resize W H (every capture hears its constraints again); hold and release (frames stay unanswered);
  // ipc-up, ipc-down; screencast DATA (a target command, DATA without its serial and braces); echo TEXT.
  void command(const std::string& line) {
    std::istringstream words(line);
    std::string action;
    words >> action;
    if (action == "close") {
      std::string id;
      words >> id;
      closeWindow(id);
    } else if (action == "resize") {
      words >> width >> height;
      for (const auto& session : sessions) {
        sendConstraints(*session);
      }
    } else if (action == "hold") {
      held = true;
    } else if (action == "release") {
      held = false;
      for (const auto& session : sessions) {
        finishFrame(*session);
      }
    } else if (action == "ipc-up") {
      ipcUp();
    } else if (action == "ipc-down") {
      ipcDown();
    } else if (action == "screencast") {
      ++commandSerial;
      std::getline(words >> std::ws, commandData);
      for (const auto& client : ipcClients) {
        send(*client, commandEvent());
      }
    } else if (action != "echo") {
      std::println("unknown command: {}", line);
    }
    std::println("done {}", line);
  }

  int inputReadable(int fd, uint32_t, void*) {
    static std::string input;
    char bytes[4096];
    const ssize_t count = read(fd, bytes, sizeof(bytes));
    if (count <= 0) {
      wl_display_terminate(display);
      return 0;
    }
    input.append(bytes, static_cast<size_t>(count));
    for (size_t end = input.find('\n'); end != std::string::npos; end = input.find('\n')) {
      command(input.substr(0, end));
      input.erase(0, end + 1);
    }
    return 0;
  }

} // namespace

int main() {
  setvbuf(stdout, nullptr, _IOLBF, 0);
  const char* socket = std::getenv("ANDROMEDA_SOCKET");
  display = wl_display_create();
  if (socket == nullptr || display == nullptr || wl_display_init_shm(display) != 0) {
    return 1;
  }
  ipcPath = socket;
  offer<wl_output_interface, kOutput, [](wl_client*, wl_resource* output) { announceOutput(output); }>(4);
  offer<ext_foreign_toplevel_list_v1_interface, kToplevelList, announceWindows>(1);
  offer<ext_output_image_capture_source_manager_v1_interface, kOutputSources, kNothing>(1);
  offer<ext_foreign_toplevel_image_capture_source_manager_v1_interface, kToplevelSources, kNothing>(1);
  offer<ext_image_copy_capture_manager_v1_interface, kCaptureManager, kNothing>(1);
  const char* name = wl_display_add_socket_auto(display);
  if (name == nullptr) {
    return 1;
  }
  wl_event_loop_add_fd(wl_display_get_event_loop(display), STDIN_FILENO, WL_EVENT_READABLE, inputReadable, nullptr);
  std::println("ready display={}", name);
  wl_display_run(display);
  ipcDown();
  wl_display_destroy_clients(display);
  wl_display_destroy(display);
  return 0;
}
