#include "shell/settings/settings_content_android.h"

#include "i18n/i18n.h"
#include "render/scene/accessible.h"
#include "shell/settings/android_model.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_picture.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_selection_style.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/input.h"
#include "ui/controls/segmented.h"
#include "ui/controls/select.h"
#include "ui/style.h"
#include "util/string_utils.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace settings {
  namespace {

    using namespace page_rows;
    using android::App;
    using Access = AndroidModel::Access;

    // Of the phone's apps on the main page: two rows' worth would push the choices off it.
    constexpr std::size_t kPhoneAppsShown = 3;

    std::string text(std::string_view key) { return i18n::tr("settings.android." + std::string(key)); }

    template <typename... Args> std::string text(std::string_view key, Args&&... args) {
      return i18n::tr("settings.android." + std::string(key), std::forward<Args>(args)...);
    }

    std::string bytes(std::uint64_t count) {
      std::string size = android::megabytes(count);
      return size.empty() ? text("under-a-mb") : size;
    }

    std::unique_ptr<Node> iconOr(std::unique_ptr<Node> icon, std::string_view glyph, float size) {
      return icon != nullptr ? std::move(icon) : symbol(glyph, size, ColorRole::Label2);
    }

    std::unique_ptr<Node> small(std::string label, float scale, std::function<void()> press) {
      return plainButton(std::move(label), ButtonVariant::Default, scale, std::move(press));
    }

    // What an app or phone is, or a part: two lines beside its picture, and what can be done with it at the end.
    std::unique_ptr<Flex> tile(
        std::unique_ptr<Node> picture, std::string title, std::string detail, std::unique_ptr<Node> action, float scale,
        ColorRole detailRole = ColorRole::Label2
    ) {
      auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * scale, .fillWidth = true});
      row->addChild(std::move(picture));
      auto words = ui::column(
          {.align = FlexAlign::Stretch,
           .gap = Tokens::spaceP2 * scale,
           .paddingV = Tokens::spaceP12 * scale,
           .flexGrow = 1.0F}
      );
      words->addChild(ui::label({
          .text = std::move(title),
          .fontSize = Style::fontSizeBody * scale,
          .fontWeight = FontWeight::SemiBold,
          .color = colorSpecFromRole(ColorRole::Label1),
          .maxLines = 1,
          .ellipsize = TextEllipsize::End,
      }));
      words->addChild(ui::label({
          .text = std::move(detail),
          .fontSize = Style::fontSizeCaption * scale,
          .color = colorSpecFromRole(detailRole),
          .maxLines = 2,
          .ellipsize = TextEllipsize::End,
      }));
      row->addChild(std::move(words));
      if (action != nullptr) {
        row->addChild(std::move(action));
      }
      return pieces::line({}, {}, std::move(row), scale);
    }

    struct Option {
      std::string value;
      std::string label;
    };

    std::unique_ptr<Node> choose(
        std::vector<Option> options, std::string_view now, float scale, std::function<void(const std::string&)> set,
        std::optional<float> width = std::nullopt
    ) {
      std::vector<std::string> labels;
      std::ranges::transform(options, std::back_inserter(labels), &Option::label);
      const auto it = std::ranges::find(options, now, &Option::value);
      ui::SelectProps props{
          .options = std::move(labels),
          .selectedIndex = it == options.end() ? std::nullopt : std::optional(std::size_t(it - options.begin())),
          .fontSize = Style::fontSizeBody * scale,
          .controlHeight = Style::controlHeight * scale,
          .glyphSize = Tokens::sizeSymbolInline * scale,
          .height = Style::controlHeight * scale,
          .onSelectionChanged = [options = std::move(options), set = std::move(set)](
                                    std::size_t index, std::string_view
                                ) { set(options[index].value); },
      };
      if (width) {
        props.width = *width * scale;
      }
      return ui::select(std::move(props));
    }

    std::unique_ptr<Flex>
    switchLine(std::string_view glyph, std::string_view key, bool on, float scale, std::function<void(bool)> set) {
      return pieces::line(
          glyph, text(key), ui::toggle({.checked = on, .scale = scale, .onChange = std::move(set)}), scale
      );
    }

    // Something to open, with how it stands in a word.
    std::unique_ptr<Flex>
    openLine(std::string_view glyph, std::string title, std::string value, float scale, std::function<void()> open) {
      auto end = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale});
      if (!value.empty()) {
        end->addChild(pieces::amountWord(std::move(value), scale));
      }
      end->addChild(chevronButton(title, scale, std::move(open)));
      return pieces::line(glyph, std::move(title), std::move(end), scale);
    }

    void addError(Flex& content, const std::string* error, float scale) {
      if (error != nullptr && !error->empty()) {
        content.addChild(pieces::note(*error, scale, ColorRole::DangerText));
      }
    }

    void addReset(Flex& content, std::string_view key, const SettingsAndroidContext& ctx) {
      auto row = ui::row({.align = FlexAlign::Center});
      row->addChild(ui::button({
          .text = text(key),
          .fontSize = Style::fontSizeBody * ctx.scale,
          .variant = ButtonVariant::Ghost,
          .minHeight = Style::controlHeight * ctx.scale,
          .paddingV = Style::spaceXs * ctx.scale,
          .paddingH = Tokens::spaceP12 * ctx.scale,
          .radius = Style::scaledRadiusMd(ctx.scale),
          .onClick = ctx.reset,
      }));
      content.addChild(std::move(row));
    }

    // Every Android app.

    std::unique_ptr<Flex> appTile(const App& app, const SettingsAndroidContext& ctx) {
      std::string detail = bytes(app.appBytes + app.dataBytes + app.cacheBytes);
      if (app.running) {
        detail += " · " + text("open-now");
      }
      return pieces::app(
          iconOr(ctx.appIcon(app.desktopId, Tokens::spaceP20 * ctx.scale), "apps", Tokens::spaceP20 * ctx.scale),
          app.name,
          chevronButton(app.name, ctx.scale, [open = ctx.openDetail, id = android_page::appDetail(app)] { open(id); }),
          pieces::note(std::move(detail), ctx.scale), ctx.scale
      );
    }

    void addHere(Flex& content, const SettingsAndroidContext& ctx) {
      const float scale = ctx.scale;
      content.addChild(pieces::heading(text("on-this-computer"), scale));
      const auto& apps = ctx.model->runner().apps;
      if (apps.empty()) {
        content.addChild(tile(
            symbol("apps", Tokens::sizeSymbol * scale, ColorRole::Label2), text("none-yet"), text("none-yet-hint"),
            small(text("install-file"), scale, ctx.chooseFile), scale
        ));
        return;
      }
      auto grid = pieces::quarters(scale);
      for (const App& app : apps) {
        grid->addChild(appTile(app, ctx));
      }
      // One or two keep the width they have among more.
      for (std::size_t i = apps.size(); i < 4; ++i) {
        grid->addChild(ui::column({}));
      }
      content.addChild(std::move(grid));
    }

    std::unique_ptr<Flex> phoneTile(const android::PhoneApp& app, const SettingsAndroidContext& ctx, bool grouped) {
      const float scale = ctx.scale;
      AndroidModel* model = ctx.model;
      auto icon = iconOr(ctx.phoneIcon(app.package, Tokens::spaceP32 * scale), "apps", Tokens::spaceP32 * scale);
      if (const auto* bringing = model->bringing(app.package)) {
        const float part = bringing->total == 0
            ? 0.0F
            : static_cast<float>(static_cast<double>(bringing->bytes) / static_cast<double>(bringing->total));
        std::unique_ptr<Node> end;
        if (bringing->installing) {
          end = ui::spinner({.spinnerSize = Tokens::sizeSymbolInline * scale, .spinning = true});
        } else {
          end = iconButton("x", text("stop-copying", "name", app.name), scale, [model, package = app.package] {
            model->stopBringing(package);
          });
        }
        return tile(
            std::move(icon), app.name,
            bringing->installing ? text("installing")
                                 : text("copying", "percent", std::to_string(static_cast<int>(part * 100.0F))),
            std::move(end), scale
        );
      }
      if (const App* here = model->runner().find(app.package)) {
        return tile(
            std::move(icon), app.name, text("here"),
            small(text("open"), scale, [package = here->package] { AndroidModel::open(package); }), scale
        );
      }
      if (!android::runsHere(app, model->runner().hasPart("phone-only"))) {
        return tile(
            std::move(icon), app.name, text("stays"), small(text("show-phone"), scale, [model] { model->showPhone(); }),
            scale
        );
      }
      const std::string* error = model->error(app.package);
      return tile(
          std::move(icon), app.name, error != nullptr ? *error : text(grouped ? "from-phone" : "can-run"),
          small(
              text(error != nullptr ? "try-again" : "bring"), scale,
              [model, package = app.package] { model->bring(package); }
          ),
          scale, error != nullptr ? ColorRole::DangerText : ColorRole::Label2
      );
    }

    // Where the phone does not show its apps: why, and what can be done about it.
    std::unique_ptr<Flex> phoneNotice(const AndroidModel::Phone& phone, const SettingsAndroidContext& ctx) {
      const float scale = ctx.scale;
      AndroidModel* model = ctx.model;
      auto picture = symbol("device-mobile", Tokens::sizeSymbol * scale, ColorRole::Label2);
      const auto notice = [&](std::string_view key, std::unique_ptr<Node> action) {
        return tile(
            std::move(picture), text(std::string(key), "phone", phone.name), text(std::string(key) + "-hint"),
            std::move(action), scale
        );
      };
      const auto spinner = [&] {
        return ui::spinner({.spinnerSize = Tokens::sizeSymbolInline * scale, .spinning = true});
      };
      const auto ask = [&](std::string_view key) { return small(text(key), scale, [model] { model->askPhone(); }); };
      switch (phone.access) {
      case Access::Off:
        return notice("phone-off", ask("phone-ask"));
      case Access::Asked:
        return notice("phone-asked", spinner());
      case Access::Denied:
        return notice("phone-denied", ask("phone-ask-again"));
      case Access::TooOld:
        return notice("phone-old", nullptr);
      case Access::Failed:
        return notice("phone-failed", ask("try-again"));
      case Access::Loading:
      case Access::Ready:
        break;
      }
      return notice("phone-loading", spinner());
    }

    void addPhone(Flex& content, const SettingsAndroidContext& ctx) {
      const float scale = ctx.scale;
      const auto& phone = ctx.model->phone();
      if (!phone) {
        content.addChild(pieces::heading(text("on-your-phone"), scale));
        content.addChild(tile(
            symbol("device-mobile-off", Tokens::sizeSymbol * scale, ColorRole::Label2), text("no-phone"),
            text("no-phone-hint"), small(text("open-link"), scale, ctx.openLink), scale
        ));
        return;
      }
      const std::string title = text("on-phone", "phone", phone->name);
      if (phone->access != Access::Ready) {
        content.addChild(pieces::heading(title, scale));
        content.addChild(phoneNotice(*phone, ctx));
        return;
      }
      const bool more = phone->apps.size() > kPhoneAppsShown;
      content.addChild(pieces::heading(
          title, scale,
          more ? small(
                     text("all-apps", "count", std::to_string(phone->apps.size())), scale,
                     [open = ctx.openDetail, name = phone->name] {
                       open(std::string(android_page::kPhone) + text("apps-on", "phone", name));
                     }
                 )
               : nullptr
      ));
      // What can come over, before what is here or has to stay.
      const bool phoneOnly = ctx.model->runner().hasPart("phone-only");
      std::vector<const android::PhoneApp*> shown;
      std::ranges::transform(phone->apps, std::back_inserter(shown), [](const auto& app) { return &app; });
      std::ranges::stable_sort(shown, {}, [&](const android::PhoneApp* app) {
        return ctx.model->bringing(app->package) != nullptr     ? 0
            : ctx.model->runner().find(app->package) != nullptr ? 3
            : android::runsHere(*app, phoneOnly)                ? 1
                                                                : 2;
      });
      shown.resize(std::min(shown.size(), kPhoneAppsShown));
      auto grid = pieces::thirds(scale);
      for (const auto* app : shown) {
        grid->addChild(phoneTile(*app, ctx, false));
      }
      for (std::size_t i = shown.size(); i < kPhoneAppsShown; ++i) {
        grid->addChild(ui::column({}));
      }
      content.addChild(std::move(grid));
      content.addChild(pieces::note(text("bring-hint"), scale));
    }

    void addEvery(Flex& content, const SettingsAndroidContext& ctx) {
      const float scale = ctx.scale;
      AndroidModel* model = ctx.model;
      const android::EveryApp& every = model->runner().every;
      const auto set = [model](std::string key) {
        return [model, key = std::move(key)](const std::string& value) { model->set({}, key, value); };
      };
      const auto flip = [model](std::string key) {
        return [model, key = std::move(key)](bool on) { model->set({}, key, on ? "yes" : "no"); };
      };
      content.addChild(pieces::heading(text("every-app"), scale));

      static constexpr std::array<std::string_view, 3> kAnswers{"ask", "stand-in", "no"};
      std::vector<ui::SegmentedOption> answers;
      for (const std::string_view answer : kAnswers) {
        answers.push_back({.label = text("first-" + std::string(answer))});
      }
      const auto at = std::ranges::find(kAnswers, every.firstAnswer);
      content.addChild(pieces::line(
          "hand-stop", text("first-answer"),
          ui::segmented({
              .options = std::move(answers),
              .selectedIndex = at == kAnswers.end() ? 0 : std::size_t(at - kAnswers.begin()),
              .scale = scale,
              .onChange = [set = set("first_answer")](std::size_t i) { set(std::string(kAnswers[i])); },
          }),
          scale
      ));
      content.addChild(pieces::note(text("stand-in-hint"), scale));

      auto grid = pieces::pairs(scale);
      std::vector<Option> places;
      std::ranges::transform(every.places, std::back_inserter(places), [](const std::string& place) {
        return Option{.value = place, .label = place};
      });
      grid->addChild(pieces::line(
          "map-pin", text("stand-in-place"),
          choose(std::move(places), every.place, scale, set("place"), metrics::kSelectWidth), scale
      ));
      grid->addChild(switchLine("app-window", "keep-size-all", every.keepSize, scale, flip("keep_size")));
      grid->addChild(switchLine("moon", "keep-running-all", every.keepRunning, scale, flip("keep_running")));
      if (model->phone()) {
        grid->addChild(switchLine("bell", "one-alert", ctx.oneAlert, scale, ctx.setOneAlert));
      } else {
        grid->addChild(openLine("bell", text("alerts"), text("notifications-page"), scale, [open = ctx.openPage] {
          open("notifications");
        }));
      }
      content.addChild(std::move(grid));

      std::vector<pieces::Chip> folders;
      for (const char* folder : {"download", "pictures", "music", "movies", "documents"}) {
        if (const auto it = every.folders.find(folder); it != every.folders.end()) {
          folders.push_back({
              .label = text(std::string("folder-") + folder),
              .on = it->second,
              .press =
                  [model, folder = std::string(folder), on = !it->second] {
                    model->set({}, "folder." + folder, on ? "yes" : "no");
                    if (folder == "pictures") { // the camera's photos are kept among them
                      model->set({}, "folder.dcim", on ? "yes" : "no");
                    }
                  },
          });
        }
      }
      content.addChild(pieces::titled(text("folders"), pieces::chips(std::move(folders), scale), scale));
    }

    void addParts(Flex& content, const SettingsAndroidContext& ctx) {
      const float scale = ctx.scale;
      AndroidModel* model = ctx.model;
      static constexpr std::array<std::pair<std::string_view, std::string_view>, 4> kParts{{
          {"web", "world"},
          {"google", "bell-ringing"},
          {"phone-only", "cpu"},
          {"voices", "volume"},
      }};
      content.addChild(pieces::heading(text("parts"), scale));
      auto grid = pieces::pairs(scale);
      for (const auto& [key, glyph] : kParts) {
        const auto& parts = model->runner().parts;
        const auto part = std::ranges::find(parts, key, &android::Part::key);
        if (part == parts.end()) {
          continue;
        }
        const std::string name(key);
        std::string detail = text("part-" + name + "-hint");
        ColorRole role = ColorRole::Label2;
        std::unique_ptr<Node> action;
        if (model->busy(name)) {
          const auto progress = model->partProgress(name);
          detail = progress ? text("downloading", "percent", std::to_string(static_cast<int>(*progress * 100.0F)))
                            : text("working");
          action = ui::spinner({.spinnerSize = Tokens::sizeSymbolInline * scale, .spinning = true});
        } else if (part->added) {
          action = small(text("part-remove"), scale, [model, name] { model->dropPart(name); });
        } else {
          action = small(text("part-add"), scale, [model, name] { model->addPart(name); });
          if (const std::string size = android::megabytes(part->downloadBytes); !size.empty()) {
            detail += " · " + size;
          }
        }
        if (const std::string* error = model->error(name); error != nullptr && !model->busy(name)) {
          detail = *error;
          role = ColorRole::DangerText;
        }
        grid->addChild(tile(
            symbol(glyph, Tokens::sizeSymbol * scale, ColorRole::Label2), text("part-" + name), std::move(detail),
            std::move(action), scale, role
        ));
      }
      content.addChild(std::move(grid));
    }

    void addMore(Flex& content, const SettingsAndroidContext& ctx) {
      const float scale = ctx.scale;
      AndroidModel* model = ctx.model;
      const android::EveryApp& every = model->runner().every;
      content.addChild(pieces::heading(text("more"), scale));
      auto grid = pieces::pairs(scale);
      std::vector<Option> passwords{{.value = "default", .label = text("none")}};
      for (const auto& [id, name] : every.passwordApps) {
        passwords.push_back({.value = id, .label = name});
      }
      grid->addChild(pieces::line(
          "key", text("password-app"),
          choose(
              std::move(passwords), every.passwordApp.empty() ? "default" : every.passwordApp, scale,
              [model](const std::string& value) { model->set({}, "password_app", value); }, metrics::kSelectWidth
          ),
          scale
      ));
      grid->addChild(switchLine("arrow-back-up", "back-swipe", every.backSwipe, scale, [model](bool on) {
        model->set({}, "back_swipe", on ? "yes" : "no");
      }));
      grid->addChild(openLine(
          "shield", text("blocked"), every.blocked.empty() ? text("none") : std::to_string(every.blocked.size()), scale,
          [open = ctx.openDetail] { open(std::string(android_page::kBlocked) + text("blocked")); }
      ));
      grid->addChild(openLine("tool", text("problems"), {}, scale, [open = ctx.openDetail] {
        open(std::string(android_page::kProblems) + text("problems"));
      }));
      content.addChild(std::move(grid));
    }

    void addMain(Flex& content, const SettingsAndroidContext& ctx) {
      addError(content, ctx.model->error(""), ctx.scale);
      addHere(content, ctx);
      addPhone(content, ctx);
      addEvery(content, ctx);
      addParts(content, ctx);
      addMore(content, ctx);
      addReset(content, "reset", ctx);
    }

    // One app.

    std::string_view glyphOf(std::string_view group) {
      static constexpr std::array<std::pair<std::string_view, std::string_view>, 13> kGlyphs{{
          {"camera", "camera"},
          {"microphone", "microphone"},
          {"location", "map-pin"},
          {"notifications", "bell"},
          {"storage", "folder"},
          {"contacts", "users"},
          {"calendar", "calendar"},
          {"call_log", "phone-call"},
          {"phone", "phone"},
          {"sms", "message"},
          {"nearby_devices", "bluetooth"},
          {"body_sensors", "heartbeat"},
          {"physical_activity", "activity"},
      }};
      const auto it = std::ranges::find(kGlyphs, group, &std::pair<std::string_view, std::string_view>::first);
      return it == kGlyphs.end() ? "hand-stop" : it->second;
    }

    // The words of an answer; the camera, the microphone and the place have their own for the real thing.
    std::string answerText(std::string_view group, std::string_view answer) {
      if (answer == "allow" && (group == "camera" || group == "microphone")) {
        return text("may-this-computer");
      }
      if (answer == "stand-in" && group == "camera") {
        return text("may-stand-in-picture");
      }
      return text("may-" + std::string(answer));
    }

    void addMayUse(Flex& content, const App& app, const SettingsAndroidContext& ctx) {
      const float scale = ctx.scale;
      std::vector<const android::MayUse*> groups;
      std::ranges::transform(app.mayUse, std::back_inserter(groups), [](const auto& may) { return &may; });
      // What people look for first, then as the runner has them.
      static constexpr std::array<std::string_view, 3> kFirst{"camera", "microphone", "location"};
      std::ranges::stable_sort(groups, {}, [](const android::MayUse* may) {
        return may->key == "notifications" ? 4 : std::ranges::find(kFirst, may->key) - kFirst.begin();
      });
      content.addChild(pieces::heading(text("may-use"), scale));
      auto grid = pieces::quarters(scale);
      for (const auto* may : groups) {
        std::vector<Option> options;
        for (const std::string& answer : may->choices) {
          options.push_back({.value = answer, .label = answerText(may->key, answer)});
        }
        grid->addChild(pieces::app(
            symbol(glyphOf(may->key), Tokens::sizeSymbol * scale, ColorRole::Label2), text("group-" + may->key),
            nullptr,
            choose(
                std::move(options), may->value, scale,
                [model = ctx.model, package = app.package, key = may->key](const std::string& value) {
                  model->set(package, key, value);
                }
            ),
            scale
        ));
      }
      for (std::size_t i = groups.size(); i < 4; ++i) {
        grid->addChild(ui::column({}));
      }
      content.addChild(std::move(grid));
    }

    std::string windowShape(std::string_view kind, bool chosen) {
      const std::string back = picture::rect({0, 0, 80, 50}, 0, picture::fill(ColorRole::Fill3));
      const auto window = [&](picture::Place at, float alpha = 1.0F) {
        return picture::rect(at, 3.0F, picture::fill(chosen ? ColorRole::Accent : ColorRole::Label3, alpha));
      };
      if (kind == "phone") {
        return back + window({31, 8, 18, 34});
      }
      if (kind == "tablet") {
        return back + window({19, 9, 42, 32});
      }
      if (kind == "any") {
        return back + window({8, 8, 64, 34});
      }
      return back + window({8, 8, 64, 34}, 0.3F) + window({31, 8, 18, 34});
    }

    void addWindow(Flex& content, const App& app, const SettingsAndroidContext& ctx) {
      const float scale = ctx.scale;
      AndroidModel* model = ctx.model;
      content.addChild(pieces::heading(text("window"), scale));
      static constexpr std::array<std::pair<std::string_view, std::string_view>, 4> kShapes{{
          {"own", "auto"},
          {"phone", "ratio:9:16"},
          {"tablet", "ratio:4:3"},
          {"any", "resizable"},
      }};
      std::vector<pieces::PictureChoice> choices;
      for (const auto& [kind, value] : kShapes) {
        const bool chosen = app.window == value;
        choices.push_back({
            .value = std::string(value),
            .label = text("window-" + std::string(kind)),
            .selected = chosen,
            .draw = [kind, chosen](float width) -> std::unique_ptr<Node> {
              Picture drawing(width, pieces::kChoiceWidth, pieces::kChoiceHeight, Tokens::radiusR8);
              drawing.art([kind, chosen] { return windowShape(kind, chosen); });
              drawing.root().setHitTestVisible(false);
              return drawing.take();
            },
        });
      }
      auto grid = pieces::pairs(scale);
      auto shapes = pieces::piece(scale);
      shapes->addChild(pieces::pictures(
          std::move(choices), scale,
          [model, package = app.package](const std::string& value) { model->set(package, "window", value); }, 64.0F
      ));
      grid->addChild(std::move(shapes));

      auto beside = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP12 * scale, .fillWidth = true});
      beside->addChild(switchLine(
          "app-window", "keep-size", app.keepSize, scale,
          [model, package = app.package](bool on) { model->set(package, "keep_size", on ? "yes" : "no"); }
      ));
      std::vector<Option> sizes{
          {.value = "default", .label = text("like-desktop")},
          {.value = "0.85", .label = text("size-smaller")},
          {.value = "1.15", .label = text("size-larger")},
          {.value = "1.3", .label = text("size-largest")},
      };
      std::string size = "default";
      if (app.size) {
        size = std::format("{:g}", std::round(*app.size * 100.0) / 100.0);
        if (!std::ranges::contains(sizes, size, &Option::value)) {
          sizes.push_back({.value = size, .label = std::format("{:.0f} %", *app.size * 100.0)});
        }
      }
      beside->addChild(pieces::line(
          "typography", text("size"),
          choose(
              std::move(sizes), size, scale,
              [model, package = app.package](const std::string& value) { model->set(package, "size", value); },
              metrics::kSelectWidth
          ),
          scale
      ));
      grid->addChild(std::move(beside));
      content.addChild(std::move(grid));
    }

    void addSpace(Flex& content, const App& app, const SettingsAndroidContext& ctx) {
      const float scale = ctx.scale;
      AndroidModel* model = ctx.model;
      content.addChild(pieces::heading(text("network-space"), scale));
      auto grid = pieces::pairs(scale);
      if (app.internet) {
        grid->addChild(switchLine("world", "internet", *app.internet, scale, [model, package = app.package](bool on) {
          model->set(package, "internet", on ? "yes" : "no");
        }));
      }
      grid->addChild(switchLine(
          "moon", "keep-running", app.keepRunning, scale,
          [model, package = app.package](bool on) { model->set(package, "keep_running", on ? "yes" : "no"); }
      ));
      content.addChild(std::move(grid));

      auto sizes = pieces::thirds(scale);
      const auto space = [&](std::string_view key, std::string_view glyph, std::uint64_t count,
                             std::unique_ptr<Node> action) {
        sizes->addChild(tile(
            symbol(glyph, Tokens::sizeSymbol * scale, ColorRole::Label2), text(key), bytes(count), std::move(action),
            scale
        ));
      };
      const bool busy = model->busy(app.package);
      space("the-app", "box", app.appBytes, nullptr);
      space(
          "own-files", "folder", app.dataBytes,
          busy ? nullptr : small(text("clear-files"), scale, [clear = ctx.clearFiles, app] { clear(app); })
      );
      space(
          "kept", "bolt", app.cacheBytes,
          busy || app.cacheBytes == 0
              ? nullptr
              : small(text("clear"), scale, [model, package = app.package] { model->clearCache(package); })
      );
      content.addChild(std::move(sizes));
    }

    void addAppMore(Flex& content, const App& app, const SettingsAndroidContext& ctx) {
      const float scale = ctx.scale;
      AndroidModel* model = ctx.model;
      const auto set = [model, package = app.package](std::string key) {
        return [model, package, key = std::move(key)](const std::string& value) { model->set(package, key, value); };
      };
      const auto flip = [model, package = app.package](std::string key) {
        return [model, package, key = std::move(key)](bool on) { model->set(package, key, on ? "yes" : "no"); };
      };
      content.addChild(pieces::heading(text("more"), scale));
      auto grid = pieces::pairs(scale);

      std::vector<Option> languages{{.value = "default", .label = text("like-desktop")}};
      for (const auto& [tag, name] : app.languages) {
        languages.push_back({.value = tag, .label = name});
      }
      grid->addChild(pieces::line(
          "language", text("language"),
          choose(
              std::move(languages), app.language.empty() ? "default" : app.language, scale, set("language"),
              metrics::kSelectWidth
          ),
          scale
      ));
      grid->addChild(pieces::line(
          "sun-moon", text("look"),
          choose(
              {{.value = "default", .label = text("like-desktop")},
               {.value = "light", .label = text("look-light")},
               {.value = "dark", .label = text("look-dark")}},
              app.look.empty() ? "default" : app.look, scale, set("look"), metrics::kSelectWidth
          ),
          scale
      ));
      grid->addChild(switchLine("link", "open-links", app.openLinks, scale, flip("open_links")));
      grid->addChild(switchLine("mouse", "finger-mouse", app.fingerMouse, scale, flip("finger_mouse")));

      auto keys = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale});
      if (app.keys && app.running) {
        // The editor stands over the running game.
        keys->addChild(small(text("keys-choose"), scale, [set = set("keys_edit")] { set("yes"); }));
      } else if (app.keys) {
        keys->addChild(pieces::amountWord(
            app.keysBound == 0 ? text("keys-open-first") : text("keys-count", "count", std::to_string(app.keysBound)),
            scale
        ));
      }
      keys->addChild(ui::toggle({.checked = app.keys, .scale = scale, .onChange = flip("keys")}));
      grid->addChild(pieces::line("device-gamepad-2", text("keys"), std::move(keys), scale));

      std::vector<Option> memory;
      for (const std::uint32_t mb : app.memoryChoices) {
        memory.push_back({.value = std::to_string(mb), .label = std::format("{} MB", mb)});
      }
      grid->addChild(pieces::line(
          "cpu", text("memory"),
          choose(std::move(memory), std::to_string(app.memory), scale, set("memory"), metrics::kSelectWidth), scale
      ));
      if (app.trouble) {
        grid->addChild(openLine(
            "file-text", text("trouble"), text("trouble-some"), scale, [tell = ctx.tellTrouble, app] { tell(app); }
        ));
      } else {
        grid->addChild(
            pieces::line("file-text", text("trouble"), pieces::amountWord(text("trouble-none"), scale), scale)
        );
      }
      grid->addChild(openLine("bell", text("sounds"), text("notifications-page"), scale, [open = ctx.openPage] {
        open("notifications");
      }));
      content.addChild(std::move(grid));
    }

    void addOneApp(Flex& content, const SettingsAndroidContext& ctx) {
      const App* app = ctx.model->runner().find(android_page::packageOf(ctx.detail));
      if (app == nullptr) {
        addEmptyState(content, "apps", text("gone"), ctx.scale);
        return;
      }
      addError(content, ctx.model->error(app->package), ctx.scale);
      addMayUse(content, *app, ctx);
      addWindow(content, *app, ctx);
      addSpace(content, *app, ctx);
      addAppMore(content, *app, ctx);
      addReset(content, "reset-app", ctx);
    }

    // The phone's apps.

    void addPhoneApps(Flex& content, const SettingsAndroidContext& ctx) {
      const float scale = ctx.scale;
      const auto& phone = ctx.model->phone();
      if (!phone) {
        addEmptyState(content, "device-mobile-off", text("no-phone"), scale, text("no-phone-hint"));
        return;
      }
      if (phone->access != Access::Ready) {
        content.addChild(phoneNotice(*phone, ctx));
        return;
      }
      const std::string wanted = StringUtils::foldForSearch(*ctx.filter);
      const bool phoneOnly = ctx.model->runner().hasPart("phone-only");
      auto can = pieces::thirds(scale);
      auto stay = pieces::thirds(scale);
      for (const auto& app : phone->apps) {
        if (!wanted.empty() && !StringUtils::foldForSearch(app.name).contains(wanted)) {
          continue;
        }
        const bool here = ctx.model->runner().find(app.package) != nullptr;
        (here || android::runsHere(app, phoneOnly) ? can : stay)->addChild(phoneTile(app, ctx, true));
      }
      const auto group = [&](std::unique_ptr<pieces::Grid> grid, std::string_view key) {
        if (grid->children().empty()) {
          return false;
        }
        for (std::size_t i = grid->children().size(); i < 3; ++i) {
          grid->addChild(ui::column({}));
        }
        content.addChild(pieces::heading(text(key), scale));
        content.addChild(std::move(grid));
        return true;
      };
      const bool some = group(std::move(can), "can-run-here");
      if (group(std::move(stay), "stay-on-phone")) {
        content.addChild(pieces::note(text("stay-hint"), scale));
      } else if (!some) {
        content.addChild(pieces::note(text(wanted.empty() ? "phone-empty" : "nothing-found"), scale));
      }
    }

    // Blocked addresses.

    void addBlocked(Flex& content, const SettingsAndroidContext& ctx) {
      const float scale = ctx.scale;
      AndroidModel* model = ctx.model;
      const std::vector<std::string>& blocked = model->runner().every.blocked;
      const auto save = [model](const std::vector<std::string>& sites) {
        model->set({}, "blocked", StringUtils::join(sites, " "));
      };
      content.addChild(pieces::note(text("blocked-hint"), scale));
      addError(content, model->error(""), scale);
      content.addChild(pieces::titled(
          text("blocked-add"),
          ui::input({
              .placeholder = "ads.example.com",
              .fontSize = Style::fontSizeBody * scale,
              .controlHeight = Style::controlHeight * scale,
              .horizontalPadding = Style::spaceSm * scale,
              .onSubmit =
                  [blocked, save](const std::string& typed) {
                    const std::string site = StringUtils::trim(typed);
                    if (!site.empty() && !std::ranges::contains(blocked, site)) {
                      auto sites = blocked;
                      sites.push_back(site);
                      save(sites);
                    }
                  },
          }),
          scale
      ));
      auto grid = pieces::pairs(scale);
      for (const std::string& site : blocked) {
        grid->addChild(pieces::line(
            "shield", site,
            iconButton(
                "x", text("blocked-remove", "site", site), scale,
                [blocked, save, site] {
                  auto sites = blocked;
                  std::erase(sites, site);
                  save(sites);
                }
            ),
            scale
        ));
      }
      if (!grid->children().empty()) {
        content.addChild(std::move(grid));
      }
    }

    // Problems.

    // The checks the page says in its own words (settings.android.problem-<kind>).
    constexpr std::array<std::string_view, 14> kProblemsInWords = {
        "pipewire",      "fdk-aac",    "libpulse",     "ffmpeg",        "keyring",        "sandbox",     "wayland",
        "cef-libraries", "disk-space", "stale-caches", "orphaned-data", "orphan-entries", "app-entries", "app-files"
    };

    void addProblems(Flex& content, const SettingsAndroidContext& ctx) {
      const float scale = ctx.scale;
      AndroidModel* model = ctx.model;
      const auto& problems = model->problems();
      if (!problems && !model->busy("doctor")) {
        model->findProblems(false);
      }
      const bool looking = model->busy("doctor");
      std::unique_ptr<Node> trailing;
      if (looking) {
        trailing = ui::spinner({.spinnerSize = Tokens::sizeSymbolInline * scale, .spinning = true});
      } else if (problems && std::ranges::any_of(*problems, &android::Problem::fixable)) {
        trailing = small(text("fix"), scale, [model] { model->findProblems(true); });
      } else {
        trailing = iconButton("refresh", text("look-again"), scale, [model] { model->findProblems(false); });
      }
      content.addChild(pieces::heading(text("found"), scale, std::move(trailing)));
      if (problems && !problems->empty()) {
        auto grid = pieces::pairs(scale);
        for (const auto& problem : *problems) {
          const bool known = std::ranges::contains(kProblemsInWords, problem.kind);
          const std::string words = "problem-" + (known ? problem.kind : "other");
          grid->addChild(tile(
              symbol("alert-circle", Tokens::sizeSymbol * scale, ColorRole::Label2), text(words), text(words + "-hint"),
              nullptr, scale
          ));
        }
        content.addChild(std::move(grid));
      } else {
        content.addChild(pieces::note(text(problems ? "all-fine" : "looking"), scale));
      }
      content.addChild(switchLine("file-text", "full-logs", model->runner().every.fullLogs, scale, [model](bool on) {
        model->set({}, "full_logs", on ? "yes" : "no");
      }));
      content.addChild(pieces::note(text("full-logs-hint"), scale));
    }

  } // namespace

  namespace android_page {

    bool owns(std::string_view detail) { return detail.starts_with("android"); }

    std::string mainDetail() { return std::string(kMain) + text("title"); }

    std::string appDetail(const App& app) { return std::string(kApp) + app.name + "\t" + app.package; }

    std::string_view packageOf(std::string_view detail) {
      const auto tab = detail.rfind('\t');
      return !detail.starts_with(kApp) || tab == std::string_view::npos ? std::string_view() : detail.substr(tab + 1);
    }

    std::string parentOf(std::string_view detail) {
      return owns(detail) && !detail.starts_with(kMain) ? mainDetail() : std::string();
    }

  } // namespace android_page

  std::unique_ptr<Flex> androidEntry(const SettingsAndroidContext& ctx) {
    const auto count = ctx.model->runner().apps.size();
    std::string value;
    if (ctx.model->state() == AndroidModel::State::Ready) {
      value = count == 0 ? text("none")
          : count == 1   ? text("one-app")
                         : text("some-apps", "count", std::to_string(count));
    }
    return openLine("device-mobile", text("title"), std::move(value), ctx.scale, [open = ctx.openDetail] {
      open(android_page::mainDetail());
    });
  }

  std::unique_ptr<Node> androidTitleIcon(const SettingsAndroidContext& ctx) {
    const App* app = ctx.model->runner().find(android_page::packageOf(ctx.detail));
    return app == nullptr ? nullptr : ctx.appIcon(app->desktopId, Tokens::spaceP32 * ctx.scale);
  }

  std::unique_ptr<Node> androidTitleActions(const SettingsAndroidContext& ctx) {
    const float scale = ctx.scale;
    AndroidModel* model = ctx.model;
    auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * scale});
    if (ctx.detail.starts_with(android_page::kMain) && model->state() == AndroidModel::State::Ready
        && !model->runner().apps.empty()) {
      if (model->busy("")) {
        row->addChild(ui::spinner({.spinnerSize = Tokens::sizeSymbolInline * scale, .spinning = true}));
      }
      row->addChild(small(text("install-file"), scale, ctx.chooseFile));
    } else if (const App* app = model->runner().find(android_page::packageOf(ctx.detail)); app != nullptr) {
      row->addChild(small(text("remove"), scale, [remove = ctx.remove, app = *app] { remove(app); }));
      row->addChild(plainButton(text("open"), ButtonVariant::Primary, scale, [package = app->package] {
        AndroidModel::open(package);
      }));
    } else if (ctx.detail.starts_with(android_page::kPhone) && model->phone()
               && model->phone()->access == Access::Ready) {
      Input* input = nullptr;
      auto field = ui::searchCapsule({
          .out = &input,
          .placeholder = text("find-app"),
          .scale = scale,
          .value = *ctx.filter,
          .clearButton = true,
          .onChange =
              [filter = ctx.filter, again = ctx.filterChanged](const std::string& typed) {
                if (*filter != typed) {
                  *filter = typed;
                  again();
                }
              },
      });
      input->inputArea()->setTabFocusKey("settings.android.find"); // each key rebuilds the page
      field->setMinWidth(metrics::kPageSearchFieldWidth * scale);
      row->addChild(std::move(field));
    }
    return row->children().empty() ? nullptr : std::move(row);
  }

  void addSettingsAndroid(Flex& content, const SettingsAndroidContext& ctx) {
    AndroidModel* model = ctx.model;
    if (model->state() == AndroidModel::State::Loading) {
      content.addChild(pieces::note(text("loading"), ctx.scale));
      return;
    }
    if (model->state() == AndroidModel::State::Failed) {
      addError(content, model->error(""), ctx.scale);
      return;
    }
    if (ctx.detail.starts_with(android_page::kApp)) {
      addOneApp(content, ctx);
    } else if (ctx.detail.starts_with(android_page::kPhone)) {
      addPhoneApps(content, ctx);
    } else if (ctx.detail.starts_with(android_page::kBlocked)) {
      addBlocked(content, ctx);
    } else if (ctx.detail.starts_with(android_page::kProblems)) {
      addProblems(content, ctx);
    } else {
      addMain(content, ctx);
    }
  }

} // namespace settings
