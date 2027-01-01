#include "input/selection_copy.h"

#include "wlr.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <string_view>
#include <unistd.h>
#include <utility>

namespace andromeda {

  namespace {
    constexpr size_t kMaxBytes = size_t{64} << 20;

    // A pipe has no MSG_NOSIGNAL, and its reader can close it at any time.
    ssize_t writeWithoutSignal(int fd, std::string_view bytes) {
      sigset_t pipe;
      sigset_t before;
      sigemptyset(&pipe);
      sigaddset(&pipe, SIGPIPE);
      pthread_sigmask(SIG_BLOCK, &pipe, &before);
      const ssize_t count = ::write(fd, bytes.data(), bytes.size());
      const int error = errno;
      if (count < 0 && error == EPIPE) {
        const timespec now{};
        sigtimedwait(&pipe, nullptr, &now);
      }
      pthread_sigmask(SIG_SETMASK, &before, nullptr);
      errno = error;
      return count;
    }

    // One end of a pipe in the event loop.
    struct Pipe {
      int fd = -1;
      wl_event_source* event = nullptr;

      Pipe() = default;
      Pipe(const Pipe&) = delete;
      Pipe& operator=(const Pipe&) = delete;
      ~Pipe() { end(); }

      void end() {
        if (wl_event_source* source = std::exchange(event, nullptr)) {
          wl_event_source_remove(source);
        }
        if (const int open = std::exchange(fd, -1); open >= 0) {
          close(open);
        }
      }
    };
  } // namespace

  struct SelectionCopy::Part {
    SelectionCopy* owner = nullptr;
    std::string type;
    std::string bytes;
    Pipe pipe;
  };

  // The transfers of all copies to the clients that paste them.
  struct SelectionCopy::Writers {
    struct Writer {
      Writers* owner = nullptr;
      std::shared_ptr<const std::string> bytes;
      size_t sent = 0;
      Pipe pipe;
    };

    explicit Writers(wl_display* display) : loop(wl_display_get_event_loop(display)) {}

    void add(int fd, std::shared_ptr<const std::string> bytes) {
      fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
      auto writer = std::make_unique<Writer>();
      writer->owner = this;
      writer->bytes = std::move(bytes);
      writer->pipe.fd = fd;
      writer->pipe.event = wl_event_loop_add_fd(loop, fd, WL_EVENT_WRITABLE, onWritable, writer.get());
      if (writer->pipe.event != nullptr) {
        active.push_back(std::move(writer));
      }
    }

    static int onWritable(int fd, uint32_t /*mask*/, void* data) {
      auto* writer = static_cast<Writer*>(data);
      const ssize_t count = writeWithoutSignal(fd, std::string_view(*writer->bytes).substr(writer->sent));
      if (count < 0 && (errno == EAGAIN || errno == EINTR)) {
        return 0;
      }
      writer->sent += static_cast<size_t>(std::max<ssize_t>(count, 0));
      if (count <= 0 || writer->sent == writer->bytes->size()) {
        std::erase_if(writer->owner->active, [writer](const auto& entry) { return entry.get() == writer; });
      }
      return 0;
    }

    wl_event_loop* loop;
    std::vector<std::unique_ptr<Writer>> active;
  };

  struct SelectionCopy::Memory {
    wlr_data_source base{};
    std::shared_ptr<Writers> writers;
    std::vector<std::pair<std::string, std::shared_ptr<const std::string>>> parts;

    static void send(wlr_data_source* source, const char* type, int32_t fd) {
      Memory* memory = wl_container_of(source, memory, base); // NOLINT(modernize-use-auto)
      const auto part = std::ranges::find(memory->parts, std::string_view(type), [](const auto& entry) {
        return std::string_view(entry.first);
      });
      if (part == memory->parts.end()) {
        close(fd);
        return;
      }
      memory->writers->add(fd, part->second);
    }

    static void destroy(wlr_data_source* source) {
      Memory* memory = wl_container_of(source, memory, base); // NOLINT(modernize-use-auto)
      delete memory;
    }
  };

  SelectionCopy::SelectionCopy(wl_display* display)
      : m_display(display), m_writers(std::make_shared<Writers>(display)) {
    m_sourceDestroy.notify = onSourceDestroy;
    wl_list_init(&m_sourceDestroy.link);
  }

  SelectionCopy::~SelectionCopy() {
    cancel();
    if (m_timer != nullptr) {
      wl_event_source_remove(m_timer);
    }
  }

  void SelectionCopy::start(wlr_data_source* source, int timeoutMs, Done done) {
    cancel();
    wl_event_loop* loop = wl_display_get_event_loop(m_display);
    if (m_timer == nullptr) {
      m_timer = wl_event_loop_add_timer(loop, onTimeout, this);
    }
    m_done = std::move(done);
    m_source = source;
    wl_signal_add(&source->events.destroy, &m_sourceDestroy);
    const auto* types = static_cast<char* const*>(source->mime_types.data);
    for (size_t i = 0; i < source->mime_types.size / sizeof(char*); ++i) {
      std::array<int, 2> ends{-1, -1};
      if (pipe2(ends.data(), O_CLOEXEC | O_NONBLOCK) != 0) {
        break;
      }
      auto part = std::make_unique<Part>();
      part->owner = this;
      part->type = types[i];
      part->pipe.fd = ends[0];
      part->pipe.event = wl_event_loop_add_fd(loop, ends[0], WL_EVENT_READABLE, onReadable, part.get());
      m_parts.push_back(std::move(part));
      // A client gets a blocking end, as from any other reader.
      fcntl(ends[1], F_SETFL, 0);
      wlr_data_source_send(source, types[i], ends[1]);
    }
    // Never from in here: the caller goes on with the source.
    if (m_timer != nullptr) {
      wl_event_source_timer_update(m_timer, m_parts.empty() ? 1 : timeoutMs);
    }
  }

  void SelectionCopy::cancel() {
    m_source = nullptr;
    wl_list_remove(&m_sourceDestroy.link);
    wl_list_init(&m_sourceDestroy.link);
    m_parts.clear();
    m_size = 0;
    m_done = {};
    if (m_timer != nullptr) {
      wl_event_source_timer_update(m_timer, 0);
    }
  }

  void SelectionCopy::onSourceDestroy(wl_listener* listener, void* /*data*/) {
    SelectionCopy* self = wl_container_of(listener, self, m_sourceDestroy); // NOLINT(modernize-use-auto)
    self->finish(false);
  }

  int SelectionCopy::onTimeout(void* data) {
    static_cast<SelectionCopy*>(data)->finish(false);
    return 0;
  }

  int SelectionCopy::onReadable(int fd, uint32_t /*mask*/, void* data) {
    auto* part = static_cast<Part*>(data);
    SelectionCopy* self = part->owner;
    std::array<char, 65536> chunk{};
    const ssize_t count = ::read(fd, chunk.data(), chunk.size());
    if (count < 0 && (errno == EAGAIN || errno == EINTR)) {
      return 0;
    }
    if (count > 0) {
      self->m_size += static_cast<size_t>(count);
      if (self->m_size > kMaxBytes) {
        self->finish(false);
        return 0;
      }
      part->bytes.append(chunk.data(), static_cast<size_t>(count));
      return 0;
    }
    part->pipe.end();
    if (std::ranges::all_of(self->m_parts, [](const auto& entry) { return entry->pipe.fd < 0; })) {
      self->finish(true);
    }
    return 0;
  }

  void SelectionCopy::finish(bool whole) {
    const std::vector<std::unique_ptr<Part>> parts = std::move(m_parts);
    const Done done = std::move(m_done);
    cancel();
    Memory* memory = nullptr;
    if (whole && std::ranges::any_of(parts, [](const auto& part) { return !part->bytes.empty(); })) {
      static constexpr wlr_data_source_impl kImpl{
          .send = Memory::send,
          .accept = nullptr,
          .destroy = Memory::destroy,
          .dnd_drop = nullptr,
          .dnd_finish = nullptr,
          .dnd_action = nullptr,
      };
      memory = new Memory{.base = {}, .writers = m_writers, .parts = {}};
      wlr_data_source_init(&memory->base, &kImpl);
      for (const auto& part : parts) {
        if (auto** slot = static_cast<char**>(wl_array_add(&memory->base.mime_types, sizeof(char*)))) {
          *slot = strdup(part->type.c_str());
          memory->parts.emplace_back(part->type, std::make_shared<const std::string>(std::move(part->bytes)));
        }
      }
    }
    if (done) {
      done(memory != nullptr ? &memory->base : nullptr);
    }
  }

} // namespace andromeda
