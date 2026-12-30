// AppClipboard while the text of a new clipboard is still being read, and what the connection keeps of a monitor that
// is gone.

#include "app/app_clipboard.h"
#include "tests/test_main.h"
#include "wayland/wayland_connection.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <print>
#include <string>
#include <utility>
#include <vector>

namespace {
  int gFailures = 0;

  void expect(bool condition, const char* message) {
    if (!condition) {
      std::println(stderr, "app_clipboard_test: {}", message);
      ++gFailures;
    }
  }

  using Read = std::function<void(const std::string& mime, std::string bytes)>;

  class SlowDisplay final : public WaylandConnection {
  public:
    void setClipboardChangedCallback(std::function<void()> changed) override { announce = std::move(changed); }
    void readClipboard(const std::vector<std::string>& /*accepted*/, Read done, std::size_t /*maxBytes*/) override {
      reads.push_back(std::move(done));
    }

    std::function<void()> announce;
    std::vector<Read> reads;
  };

  std::string pasted(AppClipboard& clipboard, std::string& out) {
    clipboard.whenClipboardText([&out](std::optional<std::string> text) { out = text.value_or("(none)"); });
    return out;
  }
} // namespace

TEST_MAIN(app_clipboard) {
  {
    SlowDisplay display;
    AppClipboard clipboard(display);
    display.announce();
    display.reads.at(0)("text/plain", "old");
    std::string field;
    expect(pasted(clipboard, field) == "old", "a known clipboard answers at once");

    display.announce(); // another app copied; it has not sent the text
    field.clear();
    expect(pasted(clipboard, field).empty(), "a paste during the read answered with the clipboard before it");
    std::string terminal;
    clipboard.requestClipboardText([&](std::optional<std::string> text) { terminal = text.value_or("(none)"); });
    expect(terminal.empty(), "a terminal paste during the read answered with the clipboard before it");
    display.reads.at(1)("text/plain", "new");
    expect(field == "new", "the paste did not get the text that arrived");
    display.reads.at(2)("text/plain", "new");
    expect(terminal == "new", "the terminal paste did not get the text that arrived");

    display.announce();
    field.clear();
    (void)pasted(clipboard, field);
    display.announce(); // copied once more before the first text came
    display.reads.at(3)("text/plain", "stale");
    expect(field.empty(), "an overtaken read answered the paste");
    display.reads.at(4)({}, {});
    expect(field == "(none)", "a clipboard without text must end the wait");
  }
  {
    WaylandConnection connection;
    auto* surface = reinterpret_cast<wl_surface*>(std::uintptr_t{0x10});
    auto* other = reinterpret_cast<wl_surface*>(std::uintptr_t{0x20});
    auto* kept = reinterpret_cast<wl_output*>(std::uintptr_t{0x100});
    auto* gone = reinterpret_cast<wl_output*>(std::uintptr_t{0x200});
    connection.notifySurfaceOutputEnter(surface, kept);
    connection.notifySurfaceOutputEnter(surface, gone);
    connection.registerSurfaceOutput(other, gone);
    connection.forgetOutput(gone);
    expect(connection.outputForSurface(surface) == kept, "a window on two monitors must stay on the one that is left");
    expect(connection.outputForSurface(other) == nullptr, "a removed monitor is still named for a window");
  }
  return gFailures == 0 ? 0 : 1;
}
