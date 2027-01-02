#include "shell/settings/settings_content_android.h"

#include "i18n/i18n.h"
#include "render/scene/accessible.h"
#include "shell/settings/android_model.h"
#include "shell/settings/settings_group.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_selection_style.h"
#include "time/time_format.h"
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
#include <cstdint>
#include <ctime>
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

    // Beside the page's name.
    std::unique_ptr<Node>
    titleButton(std::string label, ButtonVariant variant, float scale, std::function<void()> press) {
      return ui::button({
          .text = std::move(label),
          .fontSize = Style::fontSizeBody * scale,
          .variant = variant,
          .minHeight = Style::controlHeight * scale,
          .paddingV = 0.0F,
          .paddingH = Tokens::spaceP16 * scale,
          .radius = Style::scaledRadiusMd(scale),
          .onClick = std::move(press),
      });
    }

    // What an app or phone is, or a part: two lines beside its picture, and what can be done with it at the end. A row
    // among others on a card is as high as they are and no bolder.
    std::unique_ptr<Flex> twoLines(
        std::unique_ptr<Node> picture, std::string title, std::string detail, std::unique_ptr<Node> action, float scale,
        ColorRole detailRole = ColorRole::Label2, bool onPlate = false
    ) {
      auto row = ui::row({
          .align = FlexAlign::Center,
          .gap = Style::spaceMd * scale,
          .minHeight = metrics::kGroupRowHeight * scale,
          .fillWidth = true,
      });
      row->addChild(std::move(picture));
      auto words = ui::column(
          {.align = FlexAlign::Stretch,
           .gap = onPlate ? Tokens::spaceP2 * scale : 0.0F,
           .paddingV = (onPlate ? Tokens::spaceP12 : Tokens::spaceP4) * scale,
           .flexGrow = 1.0F}
      );
      words->addChild(ui::label({
          .text = std::move(title),
          .fontSize = Style::fontSizeBody * scale,
          .fontWeight = onPlate ? FontWeight::SemiBold : FontWeight::Normal,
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
      return row;
    }

    // The same on a plate of its own.
    std::unique_ptr<Flex> tile(
        std::unique_ptr<Node> picture, std::string title, std::string detail, std::unique_ptr<Node> action, float scale,
        ColorRole detailRole = ColorRole::Label2
    ) {
      return pieces::line(
          {}, {},
          twoLines(
              std::move(picture), std::move(title), std::move(detail), std::move(action), scale, detailRole, true
          ),
          scale
      );
    }

    struct Option {
      std::string value;
      std::string label;
    };

    std::unique_ptr<Node> choose(
        std::vector<Option> options, std::string_view now, float scale, std::function<void(const std::string&)> set,
        std::optional<float> width = std::nullopt, bool accent = false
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
          .configure = [accent](Select& select) { select.setAccent(accent); },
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

    // Rows that stand together on two cards, the first half on the left one.
    using Rows = std::vector<std::unique_ptr<Flex>>;

    std::unique_ptr<Flex> row(std::string_view glyph, std::string title, std::unique_ptr<Node> control, float scale) {
      auto out = labelRow(glyph, std::move(title), scale);
      out->setMinHeight(metrics::kGroupRowHeight * scale);
      out->setRadius(Style::scaledRadiusMd(scale));
      if (control != nullptr) {
        out->addChild(std::move(control));
      }
      return out;
    }

    std::unique_ptr<Node> toggle(std::string name, bool on, float scale, std::function<void(bool)> set) {
      return ui::toggle({
          .checked = on,
          .scale = scale,
          .onChange = std::move(set),
          .configure = [&](Toggle& made) { made.accessibleState().name = std::move(name); },
      });
    }

    std::unique_ptr<Flex>
    switchRow(std::string_view glyph, std::string_view key, bool on, float scale, std::function<void(bool)> set) {
      return row(glyph, text(key), toggle(text(key), on, scale, std::move(set)), scale);
    }

    std::unique_ptr<Flex>
    openRow(std::string_view glyph, std::string title, std::string value, float scale, std::function<void()> open) {
      auto out = group::link(std::move(title), std::move(value), scale, std::move(open), std::string(glyph));
      out->setGap(Style::spaceMd * scale); // as labelRow's, so names stand under each other
      return out;
    }

    void addRows(Flex& content, Rows rows, float scale) {
      if (rows.empty()) {
        return;
      }
      auto grid = pieces::pairs(scale);
      const std::size_t left = (rows.size() + 1) / 2;
      for (std::size_t from = 0; from < rows.size(); from += left) {
        auto card = group::card(scale);
        for (std::size_t i = from; i < std::min(from + left, rows.size()); ++i) {
          card->addChild(std::move(rows[i]));
        }
        group::rule(*card, scale);
        grid->addChild(std::move(card));
      }
      if (rows.size() == 1) {
        grid->addChild(ui::column({}));
      }
      content.addChild(std::move(grid));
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
      if (every.keepClosed) {
        content.addChild(switchLine("bolt", "keep-closed", *every.keepClosed, scale, flip("keep_closed")));
        content.addChild(pieces::note(text("keep-closed-hint"), scale));
      }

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

    // An extra part, where the runner has it.
    void addPart(Rows& rows, std::string_view key, std::string_view glyph, const SettingsAndroidContext& ctx) {
      const float scale = ctx.scale;
      AndroidModel* model = ctx.model;
      const auto& parts = model->runner().parts;
      const auto part = std::ranges::find(parts, key, &android::Part::key);
      if (part == parts.end()) {
        return;
      }
      const std::string name(key);
      std::string detail = text("part-" + name + "-hint");
      ColorRole role = ColorRole::Label2;
      auto action = ui::row({.align = FlexAlign::Center, .gap = Style::spaceMd * scale});
      if (model->busy(name)) {
        const auto progress = model->partProgress(name);
        detail = progress ? text("downloading", "percent", std::to_string(static_cast<int>(*progress * 100.0F)))
                          : text("working");
        action->addChild(ui::spinner({.spinnerSize = Tokens::sizeSymbolInline * scale, .spinning = true}));
      } else if (name == "google" && part->added) {
        if (part->update) {
          action->addChild(valueText(text("update-ready"), scale));
        } else if (const auto& accounts = model->accounts()) {
          action->addChild(valueText(
              accounts->empty()       ? text("no-account")
                  : accounts->size() == 1 ? accounts->front().name
                                          : text("some-accounts", "count", std::to_string(accounts->size())),
              scale
          ));
        }
        action->addChild(chevronButton(text("part-google"), scale, [open = ctx.openDetail] {
          open(std::string(android_page::kGoogle) + text("google-page"));
        }));
      } else {
        if (const std::string size = android::megabytes(part->downloadBytes); !part->added && !size.empty()) {
          detail += " · " + size;
        }
        if (part->added) {
          action->addChild(valueText(text("part-ready"), scale));
        }
        action->addChild(toggle(text("part-" + name), part->added, scale, [model, name](bool on) {
          on ? model->addPart(name) : model->dropPart(name);
        }));
      }
      if (const std::string* error = model->error(name); error != nullptr && !model->busy(name)) {
        detail = *error;
        role = ColorRole::DangerText;
      }
      rows.push_back(twoLines(
          symbol(glyph, Tokens::sizeSymbol * scale, ColorRole::Label2), text("part-" + name), std::move(detail),
          std::move(action), scale, role
      ));
    }

    void addMore(Flex& content, const SettingsAndroidContext& ctx) {
      const float scale = ctx.scale;
      AndroidModel* model = ctx.model;
      const android::EveryApp& every = model->runner().every;
      content.addChild(pieces::heading(text("more"), scale));
      Rows rows;
      if (ctx.openOrigins) {
        rows.push_back(openRow("world", text("origins"), {}, scale, ctx.openOrigins));
      }
      std::vector<Option> passwords{{.value = "default", .label = text("none")}};
      for (const auto& [id, name] : every.passwordApps) {
        passwords.push_back({.value = id, .label = name});
      }
      rows.push_back(row(
          "key", text("password-app"),
          choose(
              std::move(passwords), every.passwordApp.empty() ? "default" : every.passwordApp, scale,
              [model](const std::string& value) { model->set({}, "password_app", value); }
          ),
          scale
      ));
      addPart(rows, "voices", "volume", ctx);
      rows.push_back(openRow("shield", text("used"), {}, scale, [open = ctx.openDetail] {
        open(std::string(android_page::kUsed) + text("used"));
      }));
      rows.push_back(switchRow("arrow-back-up", "back-swipe", every.backSwipe, scale, [model](bool on) {
        model->set({}, "back_swipe", on ? "yes" : "no");
      }));
      rows.push_back(openRow("tool", text("advanced"), {}, scale, [open = ctx.openDetail] {
        open(std::string(android_page::kAdvanced) + text("advanced"));
      }));
      addRows(content, std::move(rows), scale);
    }

    // The devices an app can be told it runs on; the runner's own is this computer.
    std::vector<Option> devicesOf(const android::EveryApp& every) {
      std::vector<Option> out;
      for (const auto& [key, name] : every.devices) {
        out.push_back({.value = key, .label = key == "droiduin" ? text("device-here") : name});
      }
      return out;
    }

    // Advanced.

    std::unique_ptr<Node> figure(std::string value, float scale) {
      return ui::label({
          .text = std::move(value),
          .fontSize = Style::fontSizeBody * scale,
          .color = colorSpecFromRole(ColorRole::Label2),
          .width = Tokens::spaceP64 * scale * 1.25F,
          .maxLines = 1,
          .textAlign = TextAlign::End,
      });
    }

    void addRunning(Flex& content, const SettingsAndroidContext& ctx) {
      const float scale = ctx.scale;
      AndroidModel* model = ctx.model;
      auto card = group::card(scale);
      const auto add = [&](const std::string& package, const std::string& name, std::unique_ptr<Node> icon) {
        auto line = row({}, name, nullptr, scale);
        line->insertChildAt(0, std::move(icon));
        const auto* use = model->use(package);
        line->addChild(figure(
            use != nullptr && use->processor ? std::format("{:.0f} %", *use->processor) : std::string("–"), scale
        ));
        line->addChild(figure(use != nullptr ? bytes(use->memory) : std::string("–"), scale));
        if (model->busy(package)) {
          line->addChild(ui::spinner({.spinnerSize = Tokens::sizeControlS * scale, .spinning = true}));
        } else {
          line->addChild(iconButton("x", text("stop-app", "name", name), scale, [model, package] {
            model->stop(package);
          }));
        }
        card->addChild(std::move(line));
      };
      const float size = Tokens::spaceP24 * scale;
      for (const App& app : model->runner().apps) {
        if (app.running) {
          add(app.package, app.name, iconOr(ctx.appIcon(app.desktopId, size), "apps", size));
        }
      }
      for (const auto& helper : model->runner().helpers) {
        add(helper.package, helper.name, symbol("user", size, ColorRole::Label2));
      }
      if (!group::hasRows(*card)) {
        content.addChild(pieces::heading(text("running-now"), scale));
        content.addChild(pieces::note(text("running-none"), scale));
        return;
      }
      auto names = ui::row({.align = FlexAlign::Center, .gap = Style::spaceMd * scale});
      names->addChild(figure(text("processor"), scale));
      names->addChild(figure(text("memory-used"), scale));
      // Over the buttons that stop, and the card's own edge.
      names->addChild(ui::row({.width = (Tokens::sizeControlS + metrics::kGroupPaddingH - Tokens::spaceP4) * scale}));
      content.addChild(pieces::heading(text("running-now"), scale, std::move(names)));
      group::rule(*card, scale);
      content.addChild(std::move(card));
    }

    void addAdvanced(Flex& content, const SettingsAndroidContext& ctx) {
      const float scale = ctx.scale;
      AndroidModel* model = ctx.model;
      const android::EveryApp& every = model->runner().every;
      const auto flip = [model](std::string key) {
        return [model, key = std::move(key)](bool on) { model->set({}, key, on ? "yes" : "no"); };
      };
      const auto set = [model](std::string key) {
        return [model, key = std::move(key)](const std::string& value) { model->set({}, key, value); };
      };
      const auto open = [&ctx](std::string_view kind, std::string_view key) {
        return [open = ctx.openDetail, detail = std::string(kind) + text(key)] { open(detail); };
      };
      const auto glyph = [scale](std::string_view name) {
        return symbol(name, Tokens::sizeSymbol * scale, ColorRole::Label2);
      };
      addError(content, model->error(""), scale);
      addRunning(content, ctx);

      content.addChild(pieces::heading(text("internet"), scale));
      Rows internet;
      if (!every.devices.empty()) {
        internet.push_back(twoLines(
            glyph("activity"), text("record-connections"), text("record-connections-hint"),
            toggle(text("record-connections"), every.recordConnections, scale, flip("record_connections")), scale
        ));
      }
      internet.push_back(openRow(
          "shield", text("blocked"), every.blocked.empty() ? text("none") : std::to_string(every.blocked.size()), scale,
          open(android_page::kBlocked, "blocked")
      ));
      if (!every.devices.empty()) {
        internet.push_back(openRow(
            "network", text("proxy"),
            !every.socksProxy.empty()      ? every.socksProxy
                : !every.httpProxy.empty() ? every.httpProxy
                                           : text("off"),
            scale, open(android_page::kProxy, "proxy")
        ));
        const auto& apps = model->runner().apps;
        const auto vpn = std::ranges::count_if(apps, &App::vpn);
        internet.push_back(
            vpn == 0 ? row("lock", text("vpn"), valueText(text("none"), scale), scale)
                     : openRow(
                           "lock", text("vpn"),
                           vpn == 1 ? std::ranges::find_if(apps, &App::vpn)->name : std::to_string(vpn), scale,
                           open(android_page::kVpn, "vpn")
                       )
        );
      }
      addRows(content, std::move(internet), scale);

      content.addChild(pieces::heading(text("parts"), scale));
      Rows parts;
      addPart(parts, "phone-only", "cpu", ctx);
      addPart(parts, "web", "world", ctx);
      addPart(parts, "google", "user", ctx);
      if (every.ownRoot) {
        const auto allowed = std::ranges::count(model->runner().apps, "allow", &App::powers);
        parts.push_back(twoLines(
            glyph("lock"), text("powers"), text("powers-for"),
            [&] {
              auto end = ui::row({.align = FlexAlign::Center, .gap = Style::spaceMd * scale});
              end->addChild(valueText(
                  allowed == 0       ? text("none")
                      : allowed == 1 ? text("one-app")
                                     : text("some-apps", "count", std::to_string(allowed)),
                  scale
              ));
              end->addChild(chevronButton(text("powers"), scale, open(android_page::kPowers, "powers")));
              return end;
            }(),
            scale
        ));
      }
      if (!every.devices.empty()) {
        parts.push_back(
            row("device-mobile", text("device"), choose(devicesOf(every), every.device, scale, set("device")), scale)
        );
      }
      addRows(content, std::move(parts), scale);

      content.addChild(pieces::heading(text("drawing"), scale));
      Rows more;
      if (!every.devices.empty()) {
        std::vector<Option> ways{
            {.value = "auto", .label = text("draw-auto")}, {.value = "vulkan", .label = "Vulkan"},
            {.value = "gl", .label = "OpenGL"}, {.value = "raster", .label = text("draw-raster")}
        };
        more.push_back(
            row("palette", text("draw-with"), choose(std::move(ways), every.drawWith, scale, set("draw_with")), scale)
        );
      }
      if (every.developer) {
        more.push_back(twoLines(
            glyph("code"), text("developer"), text("developer-why"),
            toggle(text("developer"), *every.developer, scale, flip("developer")), scale
        ));
      }
      more.push_back(twoLines(
          glyph("file-text"), text("full-logs"), text("full-logs-why"),
          toggle(text("full-logs"), every.fullLogs, scale, flip("full_logs")), scale
      ));
      addRows(content, std::move(more), scale);
      content.addChild(pieces::note(text("full-logs-hint"), scale));
    }

    std::unique_ptr<Node> typed(
        std::string value, std::string placeholder, bool refused, float scale,
        std::function<void(const std::string&)> set
    ) {
      return ui::input({
          .value = std::move(value),
          .placeholder = std::move(placeholder),
          .fontSize = Style::fontSizeBody * scale,
          .controlHeight = Style::controlHeight * scale,
          .horizontalPadding = Style::spaceSm * scale,
          .invalid = refused,
          .onSubmit = [set = std::move(set)](const std::string& text) { set(StringUtils::trim(text)); },
      });
    }

    void addProxy(Flex& content, const SettingsAndroidContext& ctx) {
      const float scale = ctx.scale;
      AndroidModel* model = ctx.model;
      const android::EveryApp& every = model->runner().every;
      content.addChild(pieces::note(text("proxy-hint"), scale));
      const bool refused = model->error("") != nullptr;
      if (refused) {
        content.addChild(pieces::note(text("proxy-refused"), scale, ColorRole::DangerText));
      }
      const auto save = [model](std::string key) {
        return [model, key = std::move(key)](const std::string& to) {
          model->set({}, key, to.empty() ? "default" : to);
        };
      };
      auto grid = pieces::pairs(scale);
      grid->addChild(pieces::titled(
          text("proxy-web"), typed(every.httpProxy, "proxy.example.com:8080", refused, scale, save("http_proxy")), scale
      ));
      grid->addChild(pieces::titled(
          text("proxy-all"), typed(every.socksProxy, "127.0.0.1:1080", refused, scale, save("socks_proxy")), scale
      ));
      content.addChild(std::move(grid));
      if (!every.socksProxy.empty()) {
        content.addChild(switchLine("shield", "only-proxy", every.onlyProxy, scale, [model](bool on) {
          model->set({}, "only_proxy", on ? "yes" : "no");
        }));
      }
    }

    void addVpn(Flex& content, const SettingsAndroidContext& ctx) {
      const float scale = ctx.scale;
      AndroidModel* model = ctx.model;
      content.addChild(pieces::note(text("vpn-hint"), scale));
      Rows rows;
      for (const App& app : model->runner().apps) {
        if (app.vpn) {
          rows.push_back(row("lock", app.name, toggle(app.name, true, scale, [model, package = app.package](bool) {
                               model->set(package, "vpn", "no");
                             }), scale));
        }
      }
      if (rows.empty()) {
        content.addChild(pieces::note(text("none"), scale));
      }
      addRows(content, std::move(rows), scale);
    }

    void addGoogle(Flex& content, const SettingsAndroidContext& ctx) {
      const float scale = ctx.scale;
      AndroidModel* model = ctx.model;
      const android::Part* part = model->runner().part("google");
      if (part == nullptr || !part->added) {
        addEmptyState(content, "user", text("google-gone"), scale);
        return;
      }
      const auto glyph = [scale](std::string_view name) {
        return symbol(name, Tokens::sizeSymbol * scale, ColorRole::Label2);
      };
      const auto whole = [&](Rows rows) { // the page's full width
        auto card = group::card(scale);
        for (auto& each : rows) {
          card->addChild(std::move(each));
        }
        group::rule(*card, scale);
        content.addChild(std::move(card));
      };
      addError(content, model->error("google"), scale);

      content.addChild(pieces::heading(text("account"), scale));
      Rows who;
      const auto& accounts = model->accounts();
      if (!accounts) {
        who.push_back(row("user", text("looking"), nullptr, scale));
      } else if (accounts->empty()) {
        who.push_back(twoLines(
            glyph("user"), text("account-none"), text("account-none-hint"),
            titleButton(text("account-sign-in"), ButtonVariant::Primary, scale, [] { AndroidModel::addAccount(); }),
            scale
        ));
      } else {
        for (const auto& account : *accounts) {
          who.push_back(row(
              "user", account.name,
              small(text("part-remove"), scale, [model, account] { model->removeAccount(account); }), scale
          ));
        }
        who.push_back(row(
            "plus", text("account-another"), small(text("account-sign-in"), scale, [] { AndroidModel::addAccount(); }),
            scale
        ));
      }
      whole(std::move(who));
      content.addChild(pieces::note(text("google-hint"), scale));

      content.addChild(pieces::heading(text("google-does"), scale));
      const auto change = [model](std::string key) {
        return [model, key = std::move(key)](bool on) { model->setGoogle(key, on); };
      };
      Rows does;
      does.push_back(twoLines(
          glyph("bell"), text("google-push"), text("google-push-hint"),
          toggle(text("google-push"), part->push, scale, change("push")), scale
      ));
      does.push_back(twoLines(
          glyph("shield"), text("google-check"), text("google-check-hint"),
          toggle(text("google-check"), part->deviceCheck, scale, change("device-check")), scale
      ));
      does.push_back(twoLines(
          glyph("credit-card"), text("google-buy"), text("still-tried"),
          accounts && accounts->empty() ? valueText(text("needs-account"), scale) : nullptr, scale
      ));
      does.push_back(twoLines(glyph("map-pin"), text("google-maps"), text("still-tried"), nullptr, scale));
      addRows(content, std::move(does), scale);
      content.addChild(pieces::note(text("google-tells"), scale));

      content.addChild(pieces::heading(text("about-part"), scale));
      std::string detail = text(part->update ? "microg-old" : "microg-hint");
      std::unique_ptr<Node> action;
      if (model->busy("google")) {
        if (const auto progress = model->partProgress("google")) {
          detail = text("downloading", "percent", std::to_string(static_cast<int>(*progress * 100.0F)));
        }
        action = ui::spinner({.spinnerSize = Tokens::sizeSymbolInline * scale, .spinning = true});
      } else if (part->update) {
        if (const std::string size = android::megabytes(part->downloadBytes); !size.empty()) {
          detail += " · " + size;
        }
        action = small(text("update"), scale, [model] { model->addPart("google"); });
      } else {
        action = valueText(text("up-to-date"), scale);
      }
      Rows about;
      about.push_back(twoLines(glyph("download"), "microG", std::move(detail), std::move(action), scale));
      if (!model->busy("google")) {
        about.push_back(twoLines(
            glyph("trash"), text("google-remove"), text("google-remove-hint"),
            small(text("part-remove"), scale, [model] { model->dropPart("google"); }), scale
        ));
      }
      whole(std::move(about));
    }

    void addPowers(Flex& content, const SettingsAndroidContext& ctx) {
      const float scale = ctx.scale;
      AndroidModel* model = ctx.model;
      const auto glyph = [scale](std::string_view name) {
        return symbol(name, Tokens::sizeSymbol * scale, ColorRole::Label2);
      };
      content.addChild(pieces::note(text("powers-hint"), scale));
      addError(content, model->error(""), scale);

      content.addChild(pieces::heading(text("powers-asked"), scale));
      auto asked = group::card(scale);
      const float size = Tokens::spaceP24 * scale;
      for (const App& app : model->runner().apps) {
        if (app.powers.empty()) {
          continue;
        }
        const std::string* error = model->error(app.package);
        asked->addChild(twoLines(
            iconOr(ctx.appIcon(app.desktopId, size), "apps", size), app.name,
            error != nullptr ? *error : text("powers-is-" + app.powers),
            choose(
                {{.value = "allow", .label = text("powers-allow")},
                 {.value = "ask", .label = text("powers-ask")},
                 {.value = "no", .label = text("powers-no")}},
                app.powers, scale,
                [model, package = app.package](const std::string& value) { model->set(package, "powers", value); },
                std::nullopt, app.powers == "allow"
            ),
            scale, error != nullptr ? ColorRole::DangerText : ColorRole::Label2
        ));
      }
      if (group::hasRows(*asked)) {
        group::rule(*asked, scale);
        content.addChild(std::move(asked));
      } else {
        content.addChild(pieces::note(text("powers-none"), scale));
      }

      content.addChild(pieces::heading(text("powers-can"), scale));
      Rows can;
      for (const auto& [name, key] : {
               std::pair{"download", "powers-install"},
               std::pair{"moon", "powers-pause"},
               std::pair{"shield", "powers-change"},
               std::pair{"file-text", "powers-run"},
           }) {
        can.push_back(row(name, text(key), nullptr, scale));
      }
      addRows(content, std::move(can), scale);

      if (const auto& root = model->runner().every.ownRoot) {
        content.addChild(pieces::heading(text("root"), scale));
        auto card = group::card(scale);
        card->addChild(twoLines(
            glyph("lock"), text("root-own"), text("root-hint"),
            toggle(text("root-own"), *root, scale, [model](bool on) { model->set({}, "own_root", on ? "yes" : "no"); }),
            scale
        ));
        content.addChild(std::move(card));
      }
    }

    bool isToday(std::int64_t when, std::int64_t now) {
      return formatTimezoneUnixTime(when, "{:%F}", {}) == formatTimezoneUnixTime(now, "{:%F}", {});
    }

    // Today the time, this week the weekday, before that the date.
    std::string whenUsed(std::int64_t when, std::int64_t now) {
      constexpr std::int64_t kWeek = 6 * 24 * 3600;
      return formatTimezoneUnixTime(when, isToday(when, now) ? "{:%H:%M}" : now - when < kWeek ? "{:%A}" : "{:%d %b}", {});
    }

    void addUsed(Flex& content, const SettingsAndroidContext& ctx) {
      const float scale = ctx.scale;
      const std::int64_t now = std::time(nullptr);
      const float size = Tokens::spaceP24 * scale;
      content.addChild(pieces::note(text("used-hint"), scale));
      const auto uses = android::recentlyUsed(ctx.model->runner(), ctx.recording);
      if (uses.empty()) {
        content.addChild(pieces::note(text("used-none"), scale));
        return;
      }
      std::string_view shown;
      std::unique_ptr<Flex> card;
      const auto finish = [&] {
        if (card != nullptr) {
          group::rule(*card, scale);
          content.addChild(std::move(card));
        }
      };
      for (const android::Used& use : uses) {
        const std::string_view section = use.now ? "used-now" : isToday(use.when, now) ? "used-today" : "used-earlier";
        if (section != shown) {
          finish();
          shown = section;
          content.addChild(pieces::heading(text(section), scale));
          card = group::card(scale);
        }
        const std::string when = whenUsed(use.when, now);
        auto end = ui::row({.align = FlexAlign::Center, .gap = Style::spaceSm * scale});
        end->addChild(valueText(use.now ? text("used-since", "time", when) : when, scale));
        end->addChild(chevronButton(use.app->name, scale, [open = ctx.openDetail, page = android_page::appDetail(*use.app)] {
          open(page);
        }));
        card->addChild(twoLines(
            iconOr(ctx.appIcon(use.app->desktopId, size), "apps", size), use.app->name,
            text(use.key == "location" ? "used-location" : "group-" + use.key), std::move(end), scale
        ));
      }
      finish();
    }

    void addMain(Flex& content, const SettingsAndroidContext& ctx) {
      addError(content, ctx.model->error(""), ctx.scale);
      addHere(content, ctx);
      addPhone(content, ctx);
      addEvery(content, ctx);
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
      if (answer == "allow" && group == "location") {
        return text("may-real-location");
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
      static constexpr std::array<std::string_view, 5> kFirst{
          "location", "camera", "microphone", "contacts", "notifications"
      };
      std::ranges::stable_sort(groups, {}, [](const android::MayUse* may) {
        return std::ranges::find(kFirst, may->key) - kFirst.begin();
      });
      if (groups.empty()) {
        return;
      }
      content.addChild(pieces::heading(text("may-use"), scale));
      Rows rows;
      for (const auto* may : groups) {
        std::vector<Option> options;
        for (const std::string& answer : may->choices) {
          options.push_back({.value = answer, .label = answerText(may->key, answer)});
        }
        // What gets the user's real things stands out.
        const bool real = may->value == "allow" && may->key != "notifications";
        rows.push_back(row(
            glyphOf(may->key), text("group-" + may->key),
            choose(
                std::move(options), may->value, scale,
                [model = ctx.model, package = app.package, key = may->key](const std::string& value) {
                  model->set(package, key, value);
                },
                std::nullopt, real
            ),
            scale
        ));
      }
      addRows(content, std::move(rows), scale);
    }

    // A page under an app's: the app's name and package come after its own title.
    std::string underApp(std::string_view kind, std::string_view title, const App& app) {
      return std::string(kind) + text(title) + "\t" + app.name + "\t" + app.package;
    }

    void addExtraAccess(Flex& content, const App& app, const SettingsAndroidContext& ctx) {
      const float scale = ctx.scale;
      AndroidModel* model = ctx.model;
      const auto flip = [model, package = app.package](std::string key) {
        return [model, package, key = std::move(key)](bool on) { model->set(package, key, on ? "yes" : "no"); };
      };
      Rows rows;
      if (app.internet) {
        rows.push_back(switchRow("world", "internet", *app.internet, scale, flip("internet")));
      }
      if (app.reached) {
        const std::size_t places = app.reached->size();
        rows.push_back(openRow(
            "activity", text("reached"),
            !model->runner().every.recordConnections && places == 0 ? text("not-recorded")
                : places == 1                                       ? text("one-place")
                                  : text("some-places", "count", std::to_string(places)),
            scale, [open = ctx.openDetail, to = underApp(android_page::kReached, "reached", app)] { open(to); }
        ));
      }
      if (app.installApps) {
        rows.push_back(switchRow("download", "install-apps", *app.installApps, scale, flip("install_apps")));
      }
      if (app.fullAccess) {
        rows.push_back(switchRow("folder", "full-access", *app.fullAccess, scale, flip("full_access")));
      }
      if (rows.empty()) {
        return;
      }
      content.addChild(pieces::heading(text("extra-access"), scale));
      addRows(content, std::move(rows), scale);
      if (app.fullAccess) {
        content.addChild(pieces::note(text("extra-access-hint"), scale));
      }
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
      const auto at = std::ranges::find(kShapes, app.window, &std::pair<std::string_view, std::string_view>::second);
      Rows rows;
      if (at != kShapes.end()) {
        std::vector<ui::SegmentedOption> shapes;
        for (const auto& [kind, value] : kShapes) {
          shapes.push_back({.label = text("window-" + std::string(kind))});
        }
        rows.push_back(row(
            {}, text("window-shape"),
            ui::segmented({
                .options = std::move(shapes),
                .selectedIndex = std::size_t(at - kShapes.begin()),
                .scale = scale,
                .onChange = [model, package = app.package](std::size_t i) {
                  model->set(package, "window", std::string(kShapes[i].second));
                },
            }),
            scale
        ));
      } else {
        // A shape of the user's own, from the runner: shown as it is until another is picked.
        std::vector<Option> shapes{{.value = app.window, .label = app.window.substr(app.window.find(':') + 1)}};
        for (const auto& [kind, value] : kShapes) {
          shapes.push_back({.value = std::string(value), .label = text("window-" + std::string(kind))});
        }
        rows.push_back(row(
            {}, text("window-shape"),
            choose(std::move(shapes), app.window, scale, [model, package = app.package](const std::string& value) {
              model->set(package, "window", value);
            }),
            scale
        ));
      }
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
      rows.push_back(row(
          "typography", text("size"),
          choose(
              std::move(sizes), size, scale,
              [model, package = app.package](const std::string& value) { model->set(package, "size", value); }
          ),
          scale
      ));
      if (app.sharpness) {
        rows.push_back(row(
            "photo", text("sharpness"),
            choose(
                {{.value = "default", .label = text("sharpness-normal")},
                 {.value = "1.5", .label = text("sharpness-sharper")},
                 {.value = "2", .label = text("sharpness-sharpest")}},
                *app.sharpness > 1.0 ? std::format("{:g}", *app.sharpness) : "default", scale,
                [model, package = app.package](const std::string& value) { model->set(package, "sharpness", value); }
            ),
            scale
        ));
      }
      const auto flip = [model, package = app.package](std::string key) {
        return [model, package, key = std::move(key)](bool on) { model->set(package, key, on ? "yes" : "no"); };
      };
      rows.push_back(switchRow("app-window", "keep-size", app.keepSize, scale, flip("keep_size")));
      rows.push_back(switchRow("mouse", "finger-mouse", app.fingerMouse, scale, flip("finger_mouse")));
      if (app.fullRate) {
        rows.push_back(switchRow("device-gamepad-2", "full-rate", *app.fullRate, scale, flip("full_rate")));
      }
      addRows(content, std::move(rows), scale);
    }

    void addSpace(Flex& content, const App& app, const SettingsAndroidContext& ctx) {
      const float scale = ctx.scale;
      AndroidModel* model = ctx.model;
      addError(content, model->error(app.package), scale);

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
      Rows rows;

      std::vector<Option> languages{{.value = "default", .label = text("like-desktop")}};
      for (const auto& [tag, name] : app.languages) {
        languages.push_back({.value = tag, .label = name});
      }
      rows.push_back(row(
          "language", text("language"),
          choose(
              std::move(languages), app.language.empty() ? "default" : app.language, scale, set("language")
          ),
          scale
      ));
      rows.push_back(switchRow("moon", "keep-running", app.keepRunning, scale, flip("keep_running")));
      if (app.device) {
        auto devices = devicesOf(model->runner().every);
        devices.insert(devices.begin(), {.value = "default", .label = text("like-every-app")});
        rows.push_back(row(
            "device-mobile", text("device"),
            choose(std::move(devices), app.device->empty() ? "default" : *app.device, scale, set("device")), scale
        ));
      }
      std::vector<Option> memory;
      for (const std::uint32_t mb : app.memoryChoices) {
        memory.push_back({.value = std::to_string(mb), .label = std::format("{} MB", mb)});
      }
      rows.push_back(row(
          "cpu", text("memory"), choose(std::move(memory), std::to_string(app.memory), scale, set("memory")), scale
      ));
      rows.push_back(
          app.trouble
              ? openRow(
                    "file-text", text("trouble"), text("trouble-some"), scale,
                    [tell = ctx.tellTrouble, app] { tell(app); }
                )
              : row("file-text", text("trouble"), valueText(text("trouble-none"), scale), scale)
      );
      rows.push_back(row(
          "sun-moon", text("look"),
          choose(
              {{.value = "default", .label = text("like-desktop")},
               {.value = "light", .label = text("look-light")},
               {.value = "dark", .label = text("look-dark")}},
              app.look.empty() ? "default" : app.look, scale, set("look")
          ),
          scale
      ));
      rows.push_back(switchRow("link", "open-links", app.openLinks, scale, flip("open_links")));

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
      keys->addChild(toggle(text("keys"), app.keys, scale, flip("keys")));
      rows.push_back(row("device-gamepad-2", text("keys"), std::move(keys), scale));
      rows.push_back(openRow(
          "box", text("space"), bytes(app.appBytes + app.dataBytes + app.cacheBytes), scale,
          [open = ctx.openDetail, to = underApp(android_page::kSpace, "space", app)] { open(to); }
      ));
      rows.push_back(openRow("bell", text("sounds"), text("notifications-page"), scale, [open = ctx.openPage] {
        open("notifications");
      }));
      addRows(content, std::move(rows), scale);
    }

    void addReached(Flex& content, const App& app, const SettingsAndroidContext& ctx) {
      const float scale = ctx.scale;
      AndroidModel* model = ctx.model;
      const bool recording = model->runner().every.recordConnections;
      if (!recording) {
        content.addChild(tile(
            symbol("activity", Tokens::sizeSymbol * scale, ColorRole::Label2), text("record-connections"),
            text("record-connections-hint"),
            toggle(text("record-connections"), false, scale, [model](bool) {
              model->set({}, "record_connections", "yes");
            }),
            scale
        ));
      }
      Rows rows;
      if (app.reached) {
        for (const auto& place : *app.reached) {
          rows.push_back(row(
              place.blocked ? "shield" : "world", place.name,
              place.blocked ? valueText(text("place-blocked"), scale) : nullptr, scale
          ));
        }
      }
      if (rows.empty()) {
        if (recording) {
          content.addChild(pieces::note(text("reached-none"), scale));
        }
        return;
      }
      content.addChild(pieces::heading(text("last-day"), scale));
      addRows(content, std::move(rows), scale);
    }

    // The app a page under an app's is about.
    const App* appOver(const SettingsAndroidContext& ctx) {
      return ctx.model->runner().find(android_page::packageOf(android_page::parentOf(ctx.detail)));
    }

    void addOneApp(Flex& content, const SettingsAndroidContext& ctx) {
      const App* app = ctx.model->runner().find(android_page::packageOf(ctx.detail));
      if (app == nullptr) {
        addEmptyState(content, "apps", text("gone"), ctx.scale);
        return;
      }
      addError(content, ctx.model->error(app->package), ctx.scale);
      addMayUse(content, *app, ctx);
      addExtraAccess(content, *app, ctx);
      addWindow(content, *app, ctx);
      addAppMore(content, *app, ctx);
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
      if (!owns(detail) || detail.starts_with(kMain)) {
        return {};
      }
      if (detail.starts_with(kSpace) || detail.starts_with(kReached)) {
        const auto tab = detail.find('\t');
        return tab == std::string_view::npos ? mainDetail() : std::string(kApp) + std::string(detail.substr(tab + 1));
      }
      for (const std::string_view kind : {kBlocked, kProxy, kVpn, kGoogle, kPowers, kProblems}) {
        if (detail.starts_with(kind)) {
          return std::string(kAdvanced) + text("advanced");
        }
      }
      return mainDetail();
    }

    std::string parentTitle(std::string_view detail) {
      const std::string parent = parentOf(detail);
      const auto from = parent.find(':') + 1;
      return parent.substr(from, parent.find('\t') - from);
    }

  } // namespace android_page

  std::string androidValue(const AndroidModel& model) {
    if (model.state() != AndroidModel::State::Ready) {
      return {};
    }
    const auto count = model.runner().apps.size();
    return count == 0 ? text("none")
        : count == 1  ? text("one-app")
                      : text("some-apps", "count", std::to_string(count));
  }

  std::unique_ptr<Node> androidTitleIcon(const SettingsAndroidContext& ctx) {
    const App* app = ctx.model->runner().find(android_page::packageOf(ctx.detail));
    return app == nullptr ? nullptr : ctx.appIcon(app->desktopId, Tokens::spaceP48 * ctx.scale);
  }

  std::unique_ptr<Node> androidTitleState(const SettingsAndroidContext& ctx) {
    const App* app = ctx.model->runner().find(android_page::packageOf(ctx.detail));
    if (app == nullptr || !app->running) {
      return nullptr;
    }
    const float dot = Tokens::spaceP8 * ctx.scale;
    auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * ctx.scale});
    row->addChild(ui::box({
        .fill = colorSpecFromRole(ColorRole::Success),
        .radius = dot * 0.5F,
        .width = dot,
        .height = dot,
    }));
    row->addChild(pieces::note(text("running"), ctx.scale));
    return row;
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
      row->addChild(titleButton(text("install-file"), ButtonVariant::Default, scale, ctx.chooseFile));
    } else if (const App* app = model->runner().find(android_page::packageOf(ctx.detail)); app != nullptr) {
      if (model->busy(app->package)) {
        row->addChild(ui::spinner({.spinnerSize = Tokens::sizeSymbolInline * scale, .spinning = true}));
      }
      if (app->running) {
        row->addChild(titleButton(text("stop"), ButtonVariant::Default, scale, [model, package = app->package] {
          model->stop(package);
        }));
      }
      if (app->paused) {
        row->addChild(titleButton(text("resume"), ButtonVariant::Primary, scale, [model, package = app->package] {
          model->set(package, "paused", "no");
        }));
      } else {
        row->addChild(titleButton(
            text(app->running ? "show" : "open"), ButtonVariant::Primary, scale,
            [package = app->package] { AndroidModel::open(package); }
        ));
      }
      auto more = iconButton("dots", text("more"), scale, {});
      auto* button = static_cast<Button*>(more.get());
      button->setOnClick([button, menu = ctx.appMenu, app = *app] { menu(button, app); });
      row->addChild(std::move(more));
    } else if (ctx.detail.starts_with(android_page::kAdvanced) && model->state() == AndroidModel::State::Ready) {
      row->addChild(titleButton(text("find-problems"), ButtonVariant::Default, scale, [open = ctx.openDetail] {
        open(std::string(android_page::kProblems) + text("problems"));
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
    model->watchUse(ctx.detail.starts_with(android_page::kAdvanced));
    model->watchAccounts(
        ctx.detail.starts_with(android_page::kAdvanced) || ctx.detail.starts_with(android_page::kGoogle)
    );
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
    } else if (ctx.detail.starts_with(android_page::kSpace) || ctx.detail.starts_with(android_page::kReached)) {
      if (const App* app = appOver(ctx); app == nullptr) {
        addEmptyState(content, "apps", text("gone"), ctx.scale);
      } else if (ctx.detail.starts_with(android_page::kSpace)) {
        addSpace(content, *app, ctx);
      } else {
        addReached(content, *app, ctx);
      }
    } else if (ctx.detail.starts_with(android_page::kAdvanced)) {
      addAdvanced(content, ctx);
    } else if (ctx.detail.starts_with(android_page::kProxy)) {
      addProxy(content, ctx);
    } else if (ctx.detail.starts_with(android_page::kVpn)) {
      addVpn(content, ctx);
    } else if (ctx.detail.starts_with(android_page::kGoogle)) {
      addGoogle(content, ctx);
    } else if (ctx.detail.starts_with(android_page::kPowers)) {
      addPowers(content, ctx);
    } else if (ctx.detail.starts_with(android_page::kUsed)) {
      addUsed(content, ctx);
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
