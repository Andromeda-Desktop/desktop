#include "shell/setup/setup_import_model.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <variant>

namespace {

  using setup::Part;

  setup::Plan plan() {
    setup::Plan out;
    out.name = "Studio desk";
    out.parts = {
        {Part::Look, {.changes = 2}}, {Part::Desktop, {.changes = 0}}, {Part::Machine, {.changes = 1}},
        {Part::Command, {.changes = 2}}
    };
    out.changes = {{.part = Part::Look, .owner = "shell", .path = "theme.mode", .old = "light", .now = "dark"}};
    out.commands = {
        {.owner = "shell", .path = "hooks.started", .text = "true"},
        {.owner = "compositor", .path = "keybinds.Mod+T", .text = "foot"}
    };
    return out;
  }

  const setup::Error kRefused{"trial", "no", ""};

  template <typename T> const T& in(const setup::ImportModel& model) {
    const T* state = std::get_if<T>(&model.state());
    TEST_CHECK(state != nullptr);
    return *state;
  }

  setup::ImportModel ready() {
    setup::ImportModel model;
    TEST_CHECK(model.previewed(model.open(), plan()));
    return model;
  }

  void theDryRunDecidesTheFirstState() {
    setup::ImportModel model;
    const auto first = model.open();
    in<setup::Reading>(model);
    // Nothing but the answer moves Reading.
    TEST_CHECK(!model.setMode(setup::Mode::Add).has_value() && !model.setPart(Part::Look, false));
    TEST_CHECK(!model.setCommand("shell:hooks.started", true) && !model.apply("/f").has_value());
    TEST_CHECK(!model.applied({}));
    in<setup::Reading>(model);

    const auto second = model.open();
    TEST_CHECK(!model.previewed(first, plan()));
    in<setup::Reading>(model);
    TEST_CHECK(model.previewed(second, std::unexpected(kRefused)));
    TEST_CHECK(in<setup::Refused>(model).error == kRefused);
    TEST_CHECK(!model.previewed(second, plan()) && !model.apply("/f").has_value());

    setup::Plan same = plan();
    same.changes.clear();
    TEST_CHECK(model.previewed(model.open(), same));
    in<setup::Same>(model);
    TEST_CHECK(!model.setPart(Part::Look, true) && !model.apply("/f").has_value());
  }

  void partsAndCommandsStartAsTheyShould() {
    setup::ImportModel model = ready();
    const auto& state = in<setup::Ready>(model);
    TEST_CHECK(state.partOn(Part::Look));
    TEST_CHECK(!state.partOn(Part::Desktop)); // no change
    TEST_CHECK(!state.partOn(Part::Machine) && !state.partOn(Part::Command));
    TEST_CHECK(state.canApply() && state.mode == setup::Mode::Replace);

    TEST_CHECK(!model.setPart(Part::Desktop, true) && !model.setPart(Part::Input, true));
    TEST_CHECK(model.setPart(Part::Look, false));
    TEST_CHECK(!in<setup::Ready>(model).canApply());
    TEST_CHECK(!model.apply("/f").has_value());

    TEST_CHECK(model.setCommand("shell:hooks.started", true));
    TEST_CHECK(!model.setCommand("shell:hooks.unknown", true));
    TEST_CHECK(in<setup::Ready>(model).partOn(Part::Command) && in<setup::Ready>(model).canApply());
    TEST_CHECK(model.setPart(Part::Command, true));
    TEST_CHECK(in<setup::Ready>(model).commands.size() == 2);
    TEST_CHECK(model.setPart(Part::Command, false));
    TEST_CHECK(in<setup::Ready>(model).commands.empty());
  }

  void theOtherModeRunsTheDryRunAgain() {
    setup::ImportModel model = ready();
    TEST_CHECK(model.setPart(Part::Machine, true) && model.setCommand("shell:hooks.started", true));
    TEST_CHECK(model.setCommand("compositor:keybinds.Mod+T", true));
    TEST_CHECK(!model.setMode(setup::Mode::Replace).has_value());
    const auto add = model.setMode(setup::Mode::Add);
    TEST_CHECK(add.has_value());
    TEST_CHECK(in<setup::Ready>(model).refreshing && !in<setup::Ready>(model).canApply());
    const auto replace = model.setMode(setup::Mode::Replace);
    TEST_CHECK(replace.has_value() && !model.previewed(*add, plan()));
    TEST_CHECK(in<setup::Ready>(model).refreshing);

    setup::Plan fewer = plan();
    fewer.commands.pop_back();
    TEST_CHECK(model.previewed(*replace, fewer));
    const auto& state = in<setup::Ready>(model);
    TEST_CHECK(!state.refreshing && state.partOn(Part::Machine));
    TEST_CHECK(state.commands == std::set<std::string>{"shell:hooks.started"});

    const auto failed = model.setMode(setup::Mode::Add);
    TEST_CHECK(model.previewed(*failed, std::unexpected(kRefused)));
    in<setup::Refused>(model);
  }

  void yourOwnFilesAreAListOfTheirOwn() {
    setup::Plan own = plan();
    own.parts[Part::Files] = {.changes = 2};
    own.commands.push_back({.owner = "files", .path = "~/bin", .own = setup::OwnBrings{.folder = true}});
    own.commands.push_back({.owner = "files", .path = "~/.bashrc", .own = setup::OwnBrings{}});
    setup::ImportModel model;
    TEST_CHECK(model.previewed(model.open(), own));
    TEST_CHECK(!in<setup::Ready>(model).partOn(Part::Files));
    // The part's switch takes your files and no command; the commands' takes no file.
    TEST_CHECK(model.setPart(Part::Files, true));
    TEST_CHECK((in<setup::Ready>(model).commands == std::set<std::string>{"files:~/bin", "files:~/.bashrc"}));
    TEST_CHECK(!in<setup::Ready>(model).partOn(Part::Command));
    TEST_CHECK(model.setPart(Part::Command, true) && model.setPart(Part::Files, false));
    TEST_CHECK(in<setup::Ready>(model).commands.size() == 2 && !in<setup::Ready>(model).partOn(Part::Files));
    TEST_CHECK(model.setCommand("files:~/bin", true) && in<setup::Ready>(model).partOn(Part::Files));
    const auto request = model.apply("/f");
    TEST_CHECK(request.has_value() && (request->parts == std::vector<Part>{Part::Look}));
    TEST_CHECK(request->commands.size() == 3);
  }

  void applyingEndsDoneOrFailedAndCanBeTriedAgain() {
    setup::ImportModel model = ready();
    TEST_CHECK(model.setCommand("shell:hooks.started", true) && model.setPart(Part::Machine, true));
    const auto request = model.apply("/f.andromeda-setup");
    TEST_CHECK(request.has_value() && request->source == "/f.andromeda-setup");
    TEST_CHECK((request->parts == std::vector<Part>{Part::Look, Part::Machine}));
    TEST_CHECK((request->commands == std::vector<std::string>{"shell:hooks.started"}));
    TEST_CHECK(request->mode == setup::Mode::Replace);
    in<setup::Applying>(model);
    TEST_CHECK(!model.apply("/f").has_value() && !model.setPart(Part::Look, false));
    TEST_CHECK(!model.setMode(setup::Mode::Add).has_value() && !model.setCommand("shell:hooks.started", false));

    TEST_CHECK(model.applied(std::unexpected(kRefused)));
    TEST_CHECK(in<setup::Failed>(model).error == kRefused);
    TEST_CHECK(!model.applied({}) && !model.setPart(Part::Look, false));
    const auto again = model.apply("/f.andromeda-setup");
    TEST_CHECK(again.has_value() && again->parts == request->parts && again->commands == request->commands);
    TEST_CHECK(model.applied(std::unexpected(kRefused)));
    model.dismissFailure();
    TEST_CHECK(in<setup::Ready>(model).commands.size() == 1 && model.setPart(Part::Machine, false));
    TEST_CHECK(model.apply("/f.andromeda-setup").has_value() && model.applied({}));
    in<setup::Done>(model);
    model.dismissFailure();
    in<setup::Done>(model);
    TEST_CHECK(!model.apply("/f").has_value() && !model.applied({}));
    (void)model.open();
    in<setup::Reading>(model);
  }

} // namespace

TEST_MAIN(setup_import_model) {
  theDryRunDecidesTheFirstState();
  partsAndCommandsStartAsTheyShould();
  theOtherModeRunsTheDryRunAgain();
  yourOwnFilesAreAListOfTheirOwn();
  applyingEndsDoneOrFailedAndCanBeTriedAgain();
  return 0;
}
