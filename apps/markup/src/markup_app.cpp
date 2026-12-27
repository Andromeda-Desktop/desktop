#include "markup_app.h"

#include "app/app_window.h"
#include "core/deferred_call.h"
#include "core/input/key_modifiers.h"
#include "core/log.h"
#include "dbus/caller.h"
#include "dbus/session_bus.h"
#include "i18n/i18n.h"
#include "platform/display.h"

#include <algorithm>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace markup_app {
  namespace {

    constexpr Logger kLog("markup");
    using Options = std::map<std::string, sdbus::Variant>;

    std::string text(const Options& options, const char* key) {
      const auto it = options.find(key);
      return it != options.end() && it->second.containsValueOfType<std::string>() ? it->second.get<std::string>()
                                                                                  : std::string{};
    }

    bool flag(const Options& options, const char* key) {
      const auto it = options.find(key);
      return it != options.end() && it->second.containsValueOfType<bool>() && it->second.get<bool>();
    }

  } // namespace

  MarkupApp::MarkupApp() : DeskApp({.id = markup_wire::kApp, .name = "Mark-up", .sharedGl = false}) {
    i18n::Service::instance().addDomain("markup", ANDROMEDA_TRANSLATIONS_DIR);
  }

  MarkupApp::~MarkupApp() {
    drainExports();
    m_object.reset();
    destroyWindows();
    m_open.clear();
  }

  void MarkupApp::shutdown() { drainExports(); }

  void MarkupApp::startup() { registerCommands(); }

  void MarkupApp::exportObjects(SessionBus& bus) {
    m_object = sdbus::createObject(bus.connection(), sdbus::ObjectPath{markup_wire::kPath});
    using Reply = sdbus::Result<std::uint32_t, sdbus::UnixFd, std::uint32_t, std::uint32_t>;
    m_object
        ->addVTable(
            sdbus::registerMethod(markup_wire::kEdit)
                .withInputParamNames("picture", "width", "height", "options")
                .withOutputParamNames("how", "picture", "width", "height")
                .implementedAs([this, &bus](
                                   Reply&& result, sdbus::UnixFd fd, std::uint32_t width, std::uint32_t height,
                                   const Options& options
                               ) {
                  requireNameOwner(bus.connection(), markup_wire::kShell);
                  auto pixels = markup_wire::read(fd, width, height);
                  if (!pixels.has_value()) {
                    result.returnError(sdbus::Error(sdbus::Error::Name{markup_wire::kNotOpened}, "not a picture"));
                    return;
                  }
                  auto reply = std::make_shared<Reply>(std::move(result));
                  auto request = std::make_shared<MarkupWindow::Request>(MarkupWindow::Request{
                      .picture =
                          {.width = static_cast<int>(width),
                           .height = static_cast<int>(height),
                           .rgba = std::move(*pixels)},
                      .title = text(options, markup_wire::kTitle),
                      .folder = text(options, markup_wire::kFolder),
                      .onDisk = flag(options, markup_wire::kOnDisk),
                  });
                  whenStarted([this, reply, request] { edit(
                      std::move(*request),
                      [reply](markup_wire::How how, const markup::Picture& picture) {
                        // Whoever asked can be gone, and so can the bus.
                        try {
                          const auto sealed = markup_wire::seal(picture.rgba);
                          if (!sealed.has_value()) {
                            kLog.error("the picture could not be handed back");
                            reply->returnError(
                                sdbus::Error(
                                    sdbus::Error::Name{"org.freedesktop.DBus.Error.NoMemory"},
                                    "no memory for the picture"
                                )
                            );
                            return;
                          }
                          reply->returnResults(
                              static_cast<std::uint32_t>(how), *sealed, static_cast<std::uint32_t>(picture.width),
                              static_cast<std::uint32_t>(picture.height)
                          );
                        } catch (const sdbus::Error& e) {
                          kLog.warn("the picture could not be handed back: {}", e.what());
                        }
                      },
                      [reply] {
                        reply->returnError(sdbus::Error(sdbus::Error::Name{markup_wire::kNotOpened}, "no window"));
                      }
                  ); });
                })
        )
        .forInterface(markup_wire::kInterface);
  }

  void MarkupApp::registerCommands() {
    const auto add = [this](
                         std::string id, const char* key, std::string group, KeyChord chord,
                         std::function<void(MarkupWindow&)> run, std::function<bool(MarkupWindow&)> enabled = {}
                     ) {
      commands().add({
          .id = std::move(id),
          .label = i18n::tr(std::string("markup.") + key),
          .group = std::move(group),
          .shortcut = chord,
          .enabled =
              [this, enabled = std::move(enabled)] {
                MarkupWindow* window = active();
                return window != nullptr && (!enabled || enabled(*window));
              },
          .run =
              [this, run = std::move(run)] {
                if (MarkupWindow* window = active(); window != nullptr) {
                  run(*window);
                }
              },
      });
    };
    using markup::AnnotationTool;
    // While a text is typed the field takes these keys.
    const auto notTyping = [](MarkupWindow& window) { return !window.canvas().typing(); };
    add(
        "file.copy", "copy", "File", {XKB_KEY_c, KeyMod::Ctrl},
        [](MarkupWindow& window) { window.deliver(markup_wire::How::Copy); }, notTyping
    );
    add("file.done", "done", "File", {XKB_KEY_s, KeyMod::Ctrl},
        [](MarkupWindow& window) { window.deliver(markup_wire::How::Done); });
    add(
        "edit.undo", "undo", "Edit", {XKB_KEY_z, KeyMod::Ctrl}, [](MarkupWindow& window) { window.canvas().undo(); },
        [](MarkupWindow& window) { return !window.canvas().typing() && window.canvas().canUndo(); }
    );
    add(
        "edit.redo", "redo", "Edit", {XKB_KEY_z, KeyMod::Ctrl | KeyMod::Shift},
        [](MarkupWindow& window) { window.canvas().redo(); },
        [](MarkupWindow& window) { return !window.canvas().typing() && window.canvas().canRedo(); }
    );
    struct Entry {
      AnnotationTool tool;
      const char* key;
      std::uint32_t digit;
    };
    for (const Entry& entry : {
             Entry{AnnotationTool::Arrow, "tool.arrow", XKB_KEY_1},
             Entry{AnnotationTool::Rectangle, "tool.shape", XKB_KEY_2},
             Entry{AnnotationTool::Text, "tool.text", XKB_KEY_3},
             Entry{AnnotationTool::Numbering, "tool.number", XKB_KEY_4},
             Entry{AnnotationTool::Highlighter, "tool.highlighter", XKB_KEY_5},
             Entry{AnnotationTool::Brush, "tool.pen", XKB_KEY_6},
             Entry{AnnotationTool::Blur, "tool.blur", XKB_KEY_7},
             Entry{AnnotationTool::Crop, "tool.crop", XKB_KEY_8},
         }) {
      add(std::string("tool.") + std::string(markup::annotationToolName(entry.tool)), entry.key, "Edit",
          {entry.digit, KeyMod::Ctrl}, [tool = entry.tool](MarkupWindow& window) { window.pickTool(tool); });
    }
  }

  // It has nothing to show without a picture; a second launch only brings the window up.
  void MarkupApp::activate(const std::string& activationToken) {
    if (MarkupWindow* window = active(); window != nullptr) {
      window->window().activate(activationToken);
    } else {
      quitWhenIdle();
    }
  }

  AppWindow& MarkupApp::createWindow() {
    return addWindow({
        .appId = info().id,
        .title = i18n::tr("markup.title"),
        .width = 1280,
        .height = 804,
        .minWidth = 820,
        .minHeight = 520,
        .header = false,
        .contentFollowsSize = true,
    });
  }

  void
  MarkupApp::edit(MarkupWindow::Request request, MarkupWindow::Answer answer, const std::function<void()>& failed) {
    AppWindow& window = createWindow();
    m_open.push_back(
        std::make_unique<MarkupWindow>(
            window, std::move(request), [this] { return hour24(); }, std::move(answer),
            [this](MarkupWindow::Export job) { handOver(std::move(job)); }
        )
    );
    if (!window.open()) {
      m_open.back()->abandon();
      failed();
      closeWindow(window);
    }
  }

  void MarkupApp::handOver(MarkupWindow::Export job) {
    DeskApp::Lease hold = lease();
    {
      const std::scoped_lock lock(m_exportMutex);
      m_pendingExports.push_back({.request = std::move(job), .lease = std::move(hold)});
    }
    if (!m_exportThread.joinable()) {
      m_exportThread = std::thread([this] { exportLoop(); });
    }
    m_exportWake.notify_one();
  }

  void MarkupApp::exportLoop() {
    for (;;) {
      ExportJob job;
      {
        std::unique_lock lock(m_exportMutex);
        m_exportWake.wait(lock, [this] { return m_exportStop || !m_pendingExports.empty(); });
        if (m_pendingExports.empty()) {
          return;
        }
        job = std::move(m_pendingExports.front());
        m_pendingExports.pop_front();
      }
      markup::Picture picture =
          renderExport(*job.request.picture, job.request.document, job.request.unit, job.request.frame);
      {
        const std::scoped_lock lock(m_exportMutex);
        m_readyExports.push_back({.job = std::move(job), .picture = std::move(picture)});
      }
      DeferredCall::callLaterIfAlive(m_alive, [this] { flushExports(); });
    }
  }

  void MarkupApp::flushExports() {
    std::deque<ReadyExport> ready;
    {
      const std::scoped_lock lock(m_exportMutex);
      ready.swap(m_readyExports);
    }
    for (ReadyExport& done : ready) {
      if (done.job.request.answer) {
        done.job.request.answer(done.job.request.how, std::move(done.picture));
      }
    }
  }

  void MarkupApp::drainExports() {
    if (m_exportThread.joinable()) {
      {
        const std::scoped_lock lock(m_exportMutex);
        m_exportStop = true;
      }
      m_exportWake.notify_one();
      m_exportThread.join();
    }
    flushExports();
  }

  void MarkupApp::windowClosed(AppWindow& window) {
    std::erase_if(m_open, [&window](const auto& entry) { return &entry->window() == &window; });
  }

  MarkupWindow* MarkupApp::active() const {
    const AppWindow* window = activeWindow();
    const auto it = std::ranges::find_if(m_open, [window](const auto& entry) { return &entry->window() == window; });
    return it != m_open.end() ? it->get() : nullptr;
  }

} // namespace markup_app
