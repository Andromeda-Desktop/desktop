// Pastes whose text comes later than the key or the click: a copy in another app that is still being read, and a middle
// click while an input method composes.

#include "core/input/key_modifiers.h"
#include "core/text_clipboard.h"
#include "render/scene/input_area.h"
#include "render/scene/text_input_client.h"
#include "ui/controls/input.h"
#include "tests/test_main.h"

#include <functional>
#include <linux/input-event-codes.h>
#include <memory>
#include <optional>
#include <print>
#include <string>
#include <utility>

namespace {
  int gFailures = 0;

  void expect(bool condition, const std::string& message) {
    if (!condition) {
      std::println(stderr, "input_late_paste_test: {}", message);
      ++gFailures;
    }
  }

  using Done = std::function<void(std::optional<std::string>)>;

  class SlowClipboard final : public TextClipboard {
  public:
    std::optional<std::string> clipboardText() override { return "old"; }
    void setClipboardText(std::string /*text*/) override {}
    void whenClipboardText(Done done) override {
      if (slow) {
        waiting = std::move(done);
      } else {
        done("now");
      }
    }
    void requestPrimaryText(Done done) override { waiting = std::move(done); }
    void answer(std::optional<std::string> text) { std::exchange(waiting, {})(std::move(text)); }

    bool slow = true;
    Done waiting;
  };

  void ctrlV(Input& input) { input.inputArea()->dispatchKey('v', 'v', KeyMod::Ctrl, true); }
  void type(Input& input, char c) {
    const auto sym = static_cast<std::uint32_t>(c);
    input.inputArea()->dispatchKey(sym, sym, 0, true);
  }
} // namespace

TEST_MAIN(input_late_paste) {
  SlowClipboard clipboard;
  Input::setTextClipboard(&clipboard);
  {
    Input input;
    std::string reported;
    input.setOnChange([&](const std::string& value) { reported = value; });
    input.setValue("a");
    ctrlV(input);
    expect(input.value() == "a", "a paste before its text arrived put in \"" + input.value() + "\"");
    clipboard.answer("new");
    expect(input.value() == "anew" && reported == "anew", "the text that arrived was not pasted: \"" + input.value() + "\"");
    type(input, 'b');
    expect(input.value() == "anewb", "the caret is not after the pasted text: \"" + input.value() + "\"");
    ctrlV(input);
    clipboard.answer(std::nullopt);
    expect(input.value() == "anewb", "an empty clipboard changed the text");
    clipboard.slow = false;
    ctrlV(input);
    expect(input.value() == "anewbnow", "a known clipboard is not pasted at once: \"" + input.value() + "\"");
    clipboard.slow = true;
  }
  {
    auto input = std::make_unique<Input>();
    ctrlV(*input);
    input.reset();
    clipboard.answer("late"); // the field is gone: nothing to paste into
  }
  {
    Input input;
    input.setValue("hello");
    input.textInputApplyEdit({.preeditText = "xy", .preeditCursorBegin = 2, .preeditCursorEnd = 2, .hasPreedit = true});
    expect(input.composing() && input.value() == "helloxy", "the preedit is not shown: \"" + input.value() + "\"");
    input.inputArea()->dispatchPress(0.0F, 0.0F, BTN_MIDDLE, true);
    clipboard.answer("paste ");
    expect(input.value() == "paste hello", "a middle click while composing left \"" + input.value() + "\"");
    input.textInputResetPreedit();
    expect(input.value() == "paste hello", "the end of the composition cut the text: \"" + input.value() + "\"");
  }
  Input::setTextClipboard(nullptr);
  return gFailures == 0 ? 0 : 1;
}
