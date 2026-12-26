#include "photo_finder.h"

#include "core/blocking_pool.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "ui/files/file_format.h"

#include <array>
#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <cstring>
#include <gio/gio.h>
#include <string_view>
#include <utility>

namespace {
  constexpr Logger kLog("photo-finder");
  constexpr int kGrid = 256; // the side of the helper's answer
  constexpr std::uint8_t kNoMemory = 2; // the helper's word for it
  using State = photo_parts::Finder::State;

  std::string helperPath() {
    const char* override = std::getenv("ANDROMEDA_PHOTO_PARTS");
    return override != nullptr && *override != '\0' ? override : "/usr/lib/andromeda/andromeda-photo-parts";
  }

  GSubprocess* launch(const char* mode, bool input) {
    const std::string helper = helperPath();
    const std::array<const char*, 3> argv{helper.c_str(), mode, nullptr};
    GError* error = nullptr;
    const int flags = G_SUBPROCESS_FLAGS_STDOUT_PIPE | (input ? G_SUBPROCESS_FLAGS_STDIN_PIPE : G_SUBPROCESS_FLAGS_NONE);
    GSubprocessLauncher* launcher = g_subprocess_launcher_new(static_cast<GSubprocessFlags>(flags));
    // What it lets go of goes back to the system at once: looking at a photo takes far more than answering a press.
    g_subprocess_launcher_setenv(launcher, "MALLOC_MMAP_THRESHOLD_", "1048576", TRUE);
    GSubprocess* process = g_subprocess_launcher_spawnv(launcher, argv.data(), &error);
    g_object_unref(launcher);
    if (process == nullptr) {
      kLog.warn("{}: {}", helper, error->message);
      g_error_free(error);
    }
    return process;
  }

  bool put(GSubprocess* process, const void* data, std::size_t size) {
    return g_output_stream_write_all(g_subprocess_get_stdin_pipe(process), data, size, nullptr, nullptr, nullptr) != FALSE;
  }
  bool get(GSubprocess* process, void* data, std::size_t size) {
    gsize read = 0;
    return g_input_stream_read_all(g_subprocess_get_stdout_pipe(process), data, size, &read, nullptr, nullptr) != FALSE && read == size;
  }

  std::uint64_t numberAfter(std::string_view line, std::string_view word) {
    std::uint64_t value = 0;
    if (line.starts_with(word)) {
      line.remove_prefix(word.size());
      std::from_chars(line.data(), line.data() + line.size(), value);
    }
    return value;
  }

  // Runs `what` on the UI thread while the finder is there.
  template <typename What> void tell(const std::weak_ptr<PhotoFinder*>& self, What what) {
    DeferredCall::callLater([self, what = std::move(what)] {
      if (const auto finder = self.lock()) {
        what(**finder);
      }
    });
  }
} // namespace

PhotoFinder::PhotoFinder() { look(); }

PhotoFinder::~PhotoFinder() {
  m_self.reset();
  end(*m_serving, m_server);
  end(*m_fetching, m_fetcher);
}

void PhotoFinder::end(Line& line, std::jthread& thread) {
  {
    const std::scoped_lock lock(line.mutex);
    line.ends = true;
    line.next.reset();
    if (line.helper != nullptr) {
      g_subprocess_force_exit(line.helper);
    }
  }
  line.wake.notify_all();
  if (thread.joinable()) {
    thread.join();
  }
}

void PhotoFinder::set(State state) {
  if (state != m_state) {
    m_state = state;
    kLog.debug("photo finder {}", static_cast<int>(state)); // tests/e2e/files_photo_parts.sh
  }
  if (onChange) {
    onChange();
  }
}

std::string PhotoFinder::size() const { return formatFileSize(m_bytes); }

void PhotoFinder::look() {
  BlockingPool::instance().run<std::string>(
      m_self,
      [] {
        std::string out;
        if (GSubprocess* process = launch("state", false); process != nullptr) {
          char* text = nullptr;
          if (g_subprocess_communicate_utf8(process, nullptr, nullptr, &text, nullptr, nullptr) != FALSE && g_subprocess_get_successful(process) != FALSE && text != nullptr) {
            out = text;
          }
          g_free(text);
          g_object_unref(process);
        }
        return out;
      },
      [this](const std::string& line) {
        const auto space = line.find(' ');
        if (space == std::string::npos) {
          return; // no helper here: parts are brushed
        }
        m_bytes = numberAfter(std::string_view(line).substr(space), " ");
        m_here = line.starts_with("ready");
        set(m_here ? State::Starting : State::Absent);
      });
}

void PhotoFinder::start(std::shared_ptr<const photo_parts::Edges> photo) {
  if (!m_here || m_started || photo == nullptr) {
    return;
  }
  m_started = true;
  m_server = std::jthread([line = m_serving, photo = std::move(photo), self = std::weak_ptr(m_self)] { serve(line, photo, self); });
}

void PhotoFinder::serve(const std::shared_ptr<Line>& line, const std::shared_ptr<const photo_parts::Edges>& photo, const std::weak_ptr<PhotoFinder*>& self) {
  GSubprocess* helper = nullptr;
  {
    const std::scoped_lock lock(line->mutex);
    if (line->ends) {
      return;
    }
    helper = line->helper = launch("serve", true);
  }
  const auto finish = [&](bool wanted, State how = State::Failed) {
    const std::scoped_lock lock(line->mutex);
    line->helper = nullptr;
    if (helper != nullptr) {
      g_subprocess_force_exit(helper);
      g_object_unref(helper);
    }
    if (wanted && !line->ends) {
      tell(self, [how](PhotoFinder& finder) { finder.set(how); });
    }
  };
  const auto& picture = photo->picture;
  std::vector<std::uint8_t> message{'A', 'P', 'P', '1'};
  for (const int side : {picture.width, picture.height}) {
    for (int shift = 0; shift < 32; shift += 8) {
      message.push_back(static_cast<std::uint8_t>(static_cast<unsigned>(side) >> shift));
    }
  }
  message.reserve(message.size() + (picture.rgba.size() / 4 * 3));
  for (std::size_t i = 0; i + 3 < picture.rgba.size(); i += 4) {
    message.insert(message.end(), {picture.rgba[i], picture.rgba[i + 1], picture.rgba[i + 2]});
  }
  std::uint8_t ok = 0;
  // It may say that too little memory is free before it takes the photo.
  if (helper == nullptr || (!put(helper, message.data(), message.size()), !get(helper, &ok, 1)) || ok != 1) {
    kLog.warn("the helper did not look at the photo{}", ok == kNoMemory ? ": too little memory is free" : "");
    finish(true, ok == kNoMemory ? State::NoMemory : State::Failed);
    return;
  }
  tell(self, [](PhotoFinder& finder) { finder.set(State::Ready); });
  std::vector<std::int8_t> scores(static_cast<std::size_t>(kGrid) * static_cast<std::size_t>(kGrid));
  while (true) {
    std::optional<Question> question;
    {
      std::unique_lock lock(line->mutex);
      line->wake.wait(lock, [&] { return line->ends || line->next; });
      if (line->ends) {
        break;
      }
      question = std::exchange(line->next, std::nullopt);
    }
    const std::array<float, 2> press{question->u, question->v}; // little-endian, as every machine we run on
    if (!put(helper, press.data(), sizeof press) || !get(helper, &ok, 1) || (ok == 1 && !get(helper, scores.data(), scores.size()))) {
      finish(true);
      return;
    }
    photo_parts::MaskPtr found;
    if (ok == 1) {
      auto mask = std::make_shared<photo_edit::Mask>(photo->found(photo_parts::fromScores(scores, kGrid, picture)));
      if (!photo_parts::empty(*mask)) {
        found = std::move(mask);
      }
    }
    tell(self, [done = std::move(question->done), found = std::move(found)](PhotoFinder&) { done(found); });
  }
  finish(false);
}

void PhotoFinder::find(float u, float v, std::function<void(photo_parts::MaskPtr)> done) {
  if (!m_started) {
    return;
  }
  {
    const std::scoped_lock lock(m_serving->mutex);
    m_serving->next = Question{.u = u, .v = v, .done = std::move(done)};
  }
  m_serving->wake.notify_one();
}

void PhotoFinder::download() {
  if (m_here) {
    if (m_state == State::Failed || m_state == State::NoMemory) {
      end(*m_serving, m_server);
      m_serving = std::make_shared<Line>();
      m_started = false;
      set(State::Starting); // the host starts it again
    }
    return;
  }
  if (m_state == State::Loading || m_state == State::None) {
    return;
  }
  end(*m_fetching, m_fetcher); // the one before, which has ended or was given up
  m_fetching = std::make_shared<Line>();
  m_progress = 0.0F;
  m_fetcher = std::jthread([line = m_fetching, bytes = m_bytes, self = std::weak_ptr(m_self)] { fetch(line, bytes, self); });
  set(State::Loading);
}

void PhotoFinder::cancelDownload() {
  if (m_state != State::Loading) {
    return;
  }
  {
    // The end of its stdin has the helper clear away what it has so far.
    const std::scoped_lock lock(m_fetching->mutex);
    if (m_fetching->helper != nullptr) {
      g_output_stream_close(g_subprocess_get_stdin_pipe(m_fetching->helper), nullptr, nullptr);
    }
  }
  set(State::Absent);
}

void PhotoFinder::fetch(const std::shared_ptr<Line>& line, std::uint64_t bytes, const std::weak_ptr<PhotoFinder*>& self) {
  GSubprocess* helper = nullptr;
  {
    const std::scoped_lock lock(line->mutex);
    if (line->ends) {
      return;
    }
    helper = line->helper = launch("download", true);
  }
  State end = State::Failed;
  if (helper != nullptr) {
    GDataInputStream* lines = g_data_input_stream_new(g_subprocess_get_stdout_pipe(helper));
    while (char* text = g_data_input_stream_read_line(lines, nullptr, nullptr, nullptr)) {
      const std::string_view said(text);
      if (const auto have = numberAfter(said, "have "); have > 0) {
        tell(self, [progress = static_cast<float>(static_cast<double>(have) / static_cast<double>(std::max<std::uint64_t>(1, bytes)))](PhotoFinder& finder) {
          if (finder.m_state == State::Loading) {
            finder.m_progress = progress;
            finder.set(State::Loading);
          }
        });
      } else if (said == "done") {
        end = State::Starting;
      } else if (said == "failed offline") {
        end = State::Offline;
      } else if (said == "failed no-space") {
        end = State::NoSpace;
      }
      g_free(text);
    }
    g_object_unref(lines);
  }
  {
    const std::scoped_lock lock(line->mutex);
    line->helper = nullptr;
    if (helper != nullptr) {
      g_object_unref(helper);
    }
  }
  tell(self, [end, line](PhotoFinder& finder) {
    if (finder.m_fetching != line || (finder.m_state != State::Loading && end != State::Starting)) {
      return; // given up, or another one began
    }
    finder.m_here = end == State::Starting;
    finder.set(end);
  });
}
