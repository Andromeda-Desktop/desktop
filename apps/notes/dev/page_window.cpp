// Throwaway: one window with the page alone, for screenshots and driven checks until the app window is here.
// argv[1] is a Markdown file below NOTES_DEV_ROOT (its folder when unset). NOTES_DEV_SCALE, _DARK, _WIDTH, _READONLY,
// _ROOM; _OUT gets the body after each edit, _LOG the links opened and files copied; _PICK stands in for the chooser;
// _DRAG (paths, `:` between) starts a drag when the strip above the title is pressed; _SWITCH is shown before a copy
// is answered; _TWO opens a second window whose page shares the first one's note; _CLOCK=12 for a 12-hour clock;
// _ADOPT is adopted as a merge after the first edit; _SMALL is the small window's page between its top and bottom
// lines; _HEIGHT; _REVEAL (`index:line`) is revealed before the first layout.
#include "app/app_window.h"
#include "app/desk_app.h"
#include "app/file_chooser.h"
#include "core/blocking_pool.h"
#include "core/deferred_call.h"
#include "i18n/i18n_service.h"
#include "notes/store.h"
#include "page.h"
#include "page_files.h"
#include "platform/display.h"
#include "platform/drop_target.h"
#include "platform/toplevel.h"
#include "protocols/uri.h"
#include "render/scene/input_area.h"

#include <cstdlib>
#include <fstream>
#include <linux/input-event-codes.h>
#include <sstream>

namespace {

  const char* env(const char* name) { return std::getenv(name); }

  void log(const std::string& line) {
    if (const char* file = env("NOTES_DEV_LOG")) {
      std::ofstream(file, std::ios::app) << line << '\n';
    }
  }

  std::string read(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    return text.str();
  }

  std::vector<std::filesystem::path> pathsOf(const char* list) {
    std::vector<std::filesystem::path> out;
    std::stringstream in(list);
    for (std::string item; std::getline(in, item, ':');) {
      out.emplace_back(item);
    }
    return out;
  }

  class PageApp final : public DeskApp {
  public:
    explicit PageApp(std::filesystem::path file)
        : DeskApp({.id = "dev.andromeda.NotesPageDev", .name = "Notes page"}), m_file(std::move(file)),
          m_root(env("NOTES_DEV_ROOT") != nullptr ? std::filesystem::path(env("NOTES_DEV_ROOT")) : m_file.parent_path()),
          m_page(m_root, events(m_page, "a", m_window)), m_second(m_root, events(m_second, "b", m_secondWindow)) {}

  protected:
    AppWindow& createWindow() override {
      i18n::Service::instance().addDomain("notes", ANDROMEDA_TRANSLATIONS_DIR);
      setColorScheme(env("NOTES_DEV_DARK") != nullptr ? ColorScheme::Dark : ColorScheme::Light);
      const float scale = env("NOTES_DEV_SCALE") != nullptr ? std::strtof(env("NOTES_DEV_SCALE"), nullptr) : 1.0F;
      m_page.setScale(scale);
      followClock();
      if (env("NOTES_DEV_ROOM") != nullptr) {
        m_page.setRoom(std::strtoull(env("NOTES_DEV_ROOM"), nullptr, 10));
      }
      m_page.show(read(m_file), m_file.parent_path(), env("NOTES_DEV_READONLY") == nullptr, 1);
      const float wide = env("NOTES_DEV_WIDTH") != nullptr ? std::strtof(env("NOTES_DEV_WIDTH"), nullptr) : 520.0F;
      const float tall = env("NOTES_DEV_HEIGHT") != nullptr ? std::strtof(env("NOTES_DEV_HEIGHT"), nullptr) : 804.0F;
      const bool small = env("NOTES_DEV_SMALL") != nullptr;
      m_page.setSmall(small);
      if (const char* spec = env("NOTES_DEV_REVEAL")) {
        const std::string_view text(spec);
        const std::size_t colon = text.find(':');
        m_page.reveal({std::string(text.substr(colon + 1)), std::strtoull(spec, nullptr, 10)});
      }
      AppWindow& window = addWindow(
          {.width = static_cast<std::uint32_t>(wide * scale),
           .height = static_cast<std::uint32_t>(tall * scale),
           .minWidth = 200}
      );
      m_window = &window;
      window.setUiScale(scale); // as the desktop's appearance does
      m_chooser = std::make_unique<desk::FileChooser>(bus());
      m_drop = std::make_unique<notes::PageDrop>(loop().display(), window, m_page);
      window.setContentBuilder([this, &window, small, scale](Renderer& /*renderer*/, float width, float height) {
        const float line = small ? 48.0F * scale : 0.0F;
        followClock(); // a changed desktop clock rebuilds the window
        auto node = m_page.build(width, height - 2.0F * line);
        if (small) {
          auto root = std::make_unique<Node>();
          root->setSize(width, height);
          node->setPosition(0.0F, line);
          root->addChild(std::move(node));
          node = std::move(root);
        }
        m_drop->follow();
        m_page.focus();
        if (env("NOTES_DEV_DRAG") != nullptr) {
          auto root = std::make_unique<Node>();
          root->setSize(width, height);
          root->addChild(std::move(node));
          auto strip = std::make_unique<InputArea>();
          strip->setFrameSize(width, 24.0F);
          strip->setOnPress([this, &window](const InputArea::PointerData& data) {
            if (data.pressed && data.button == BTN_LEFT) {
              drag(window);
            }
          });
          root->addChild(std::move(strip));
          return std::unique_ptr<Node>(std::move(root));
        }
        return node;
      });
      if (env("NOTES_DEV_TWO") != nullptr) {
        m_second.setScale(scale);
        m_second.share(m_page);
        AppWindow& other = addWindow(
            {.width = static_cast<std::uint32_t>(wide * scale), .height = static_cast<std::uint32_t>(804 * scale)}
        );
        m_secondWindow = &other;
        other.setUiScale(scale);
        m_secondDrop = std::make_unique<notes::PageDrop>(loop().display(), other, m_second);
        other.setContentBuilder([this](Renderer& /*renderer*/, float width, float height) {
          auto node = m_second.build(width, height);
          m_secondDrop->follow();
          return node;
        });
        log(other.open() ? "second window" : "second window failed");
      }
      return window;
    }

  private:
    void followClock() {
      const bool hours24 = env("NOTES_DEV_CLOCK") == nullptr && hour24();
      m_page.setClock(hours24);
      m_second.setClock(hours24);
      m_page.setReminds(noteReminders());
      m_second.setReminds(noteReminders());
    }

    void drag(AppWindow& window) {
      std::vector<std::string> uris;
      for (const auto& path : pathsOf(env("NOTES_DEV_DRAG"))) {
        uris.push_back(uri::fileUri(path.string()));
      }
      const bool started = loop().display().startDrag(
          *window.surface(),
          {.mimeTypes = {uri::kUriListMime},
           .data = [body = uri::joinUriList(uris)](const std::string&) { return body; },
           .finished = [](std::uint32_t action, bool dropped) { log("drag " + std::to_string(action) + (dropped ? " dropped" : " refused")); }}
      );
      log(started ? "drag started" : "drag not started");
    }

    notes::PageEvents events(notes::Page& page, const char* name, AppWindow*& window) {
      return {
          .edited = [this, &page, name] {
            log(std::string("edited ") + name);
            if (const char* out = env("NOTES_DEV_OUT")) {
              std::ofstream(out, std::ios::trunc) << page.body();
            }
            if (const char* merged = env("NOTES_DEV_ADOPT"); merged != nullptr && !std::exchange(m_adopted, true)) {
              DeferredCall::callLaterIfAlive(m_alive, [&page, text = read(merged)] {
                page.adopt(text);
                log("adopted");
              });
            }
          },
          .openLink = [](const std::string& uri) { log("open " + uri); },
          .copy =
              [this](std::vector<desk::notes::Attachment> files, std::function<void(notes::Copied)> done) {
                BlockingPool::instance().run<notes::Copied>(
                    m_alive,
                    [root = m_root, files = std::move(files)]() -> notes::Copied {
                      std::vector<std::filesystem::path> kept;
                      for (const auto& file : files) {
                        const auto path = desk::notes::attach(root, file);
                        if (!path) {
                          return std::nullopt;
                        }
                        kept.push_back(*path);
                      }
                      return kept;
                    },
                    [this, done = std::move(done)](const notes::Copied& copied) {
                      for (const auto& path : copied.value_or(std::vector<std::filesystem::path>{})) {
                        log("kept " + path.string());
                      }
                      if (const char* other = env("NOTES_DEV_SWITCH")) {
                        m_page.show(read(other), std::filesystem::path(other).parent_path(), true, 2);
                      }
                      done(copied);
                    }
                );
              },
          .change =
              [this](std::uint64_t note, const notes::LateEdits& edits) {
                desk::notes::Store store(m_root, [](const std::filesystem::path&, std::string_view) { return false; });
                for (const auto& edit : edits(m_file.parent_path())) {
                  const auto saved = store.edit(m_file.lexically_relative(m_root), edit);
                  log("late edit of note " + std::to_string(note) + (saved ? " saved" : " failed"));
                }
              },
          .pickPictures =
              [this](notes::Files files) {
                if (const char* picked = env("NOTES_DEV_PICK")) {
                  std::vector<desk::notes::Attachment> out;
                  for (auto& path : pathsOf(picked)) {
                    out.push_back({.source = std::move(path), .name = {}, .bytes = {}});
                  }
                  files(std::move(out));
                } else {
                  notes::pickPictures(*m_chooser, *m_window, std::move(files));
                }
              },
          .pastePicture = [this](notes::Files files) { notes::pastePicture(loop().display(), std::move(files)); },
          .window = [&window] { return window; },
      };
    }

    std::filesystem::path m_file;
    std::filesystem::path m_root;
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
    bool m_adopted = false;
    AppWindow* m_window = nullptr;
    AppWindow* m_secondWindow = nullptr;
    std::unique_ptr<desk::FileChooser> m_chooser;
    notes::Page m_page;
    notes::Page m_second;
    std::unique_ptr<notes::PageDrop> m_drop;
    std::unique_ptr<notes::PageDrop> m_secondDrop;
  };

} // namespace

int main(int argc, char* argv[]) {
  if (argc < 2) {
    return 2;
  }
  PageApp app(argv[1]);
  int count = 1;
  return app.run(count, argv);
}
