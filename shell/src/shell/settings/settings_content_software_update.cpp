#include "shell/settings/settings_content_software_update.h"

#include "dbus/andromeda/app_access.h"
#include "dbus/andromeda/software_update_service.h"
#include "i18n/i18n.h"
#include "shell/settings/settings_content_common.h"
#include "shell/settings/settings_group.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_row_pieces.h"
#include "system/distro_info.h"
#include "system/update_problem.h"
#include "ui/builders.h"
#include "ui/controls/flex.h"
#include "ui/controls/progress_bar.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <array>
#include <cctype>
#include <cstdint>
#include <ctime>
#include <format>
#include <ranges>
#include <utility>

namespace settings {

  namespace {

    namespace rows = page_rows;
    using RunState = SoftwareUpdateService::RunState;

    const std::string& distroName() {
      static const std::string name = [] {
        const auto info = DistroDetector::detect();
        return info && !info->name.empty() ? info->name : std::string("Linux");
      }();
      return name;
    }

    constexpr std::array<std::string_view, 6> kGroups{"andromeda", "system", "apps", "snaps", "firmware", "held"};

    std::string sizeText(std::uint64_t bytes) {
      constexpr double kMb = 1000.0 * 1000.0;
      if (static_cast<double>(bytes) >= 1000.0 * kMb) {
        return std::format("{:.1f} GB", static_cast<double>(bytes) / (1000.0 * kMb));
      }
      return std::format("{:.0f} MB", std::max(1.0, static_cast<double>(bytes) / kMb));
    }

    std::uint64_t groupBytes(const SoftwareUpdateService& service, std::string_view group) {
      std::uint64_t bytes = 0;
      for (const auto& update : service.updates()) {
        bytes += update.group == group ? update.sizeBytes : 0;
      }
      return bytes;
    }

    std::size_t groupCount(const SoftwareUpdateService& service, std::string_view group) {
      return static_cast<std::size_t>(std::ranges::count(service.updates(), group, &SoftwareUpdate::group));
    }

    std::string dateText(std::int64_t when) {
      const auto then = static_cast<std::time_t>(when);
      const auto now = std::time(nullptr);
      std::tm tm{};
      std::tm today{};
      localtime_r(&then, &tm);
      localtime_r(&now, &today);
      char text[64];
      const bool sameDay = tm.tm_year == today.tm_year && tm.tm_yday == today.tm_yday;
      std::strftime(text, sizeof(text), sameDay ? "%H:%M" : tm.tm_year == today.tm_year ? "%d %b, %H:%M" : "%d %b %Y", &tm);
      return sameDay ? i18n::tr("settings.update.today", "time", std::string(text)) : std::string(text);
    }

    std::string lastCheckText(std::int64_t when) {
      return when <= 0 ? std::string{} : i18n::tr("settings.update.last-check", "time", dateText(when));
    }

    // Where a group's updates come from: Andromeda's packages are in the same check as the system's.
    std::string_view sourceOf(std::string_view group) { return group == "andromeda" ? std::string_view("system") : group; }

    std::string sourceName(std::string_view name) {
      if (name == "system" || name == "news") {
        return i18n::tr("settings.update.source." + std::string(name), "distro", distroName());
      }
      return i18n::tr("settings.update.group." + std::string(name));
    }

    // What went wrong and what to do, in one sentence.
    std::string failureText(const SoftwareUpdateSource& source) {
      return i18n::tr("settings.update.reason." + source.reason);
    }

    bool failed(const SoftwareUpdateSource* source) { return source != nullptr && source->state == "failed"; }

    // A failure in plain words; `otherTitle` and `otherBody` speak for one that has no words of its own.
    struct Plain {
      std::string title;
      std::string body;
    };
    Plain plain(UpdateProblem problem, std::string_view otherTitle, std::string otherBody = {}) {
      const UpdateProblemText text = updateProblemText(problem);
      if (!text.title.empty()) {
        return {.title = i18n::tr(text.title), .body = i18n::tr(text.body)};
      }
      return {.title = i18n::tr(otherTitle), .body = otherBody.empty() ? i18n::tr(text.body) : std::move(otherBody)};
    }

    std::string technicalText(const SoftwareUpdateError& error) {
      return error.name.empty() ? error.message : error.name + ": " + error.message;
    }

    // How updates stand: what, in words under it, and its buttons at the end. A symbol only for what went wrong.
    Flex* addUpdateCard(Flex& content, rows::Hero hero, float scale) {
      auto owned = group::card(scale);
      Flex* card = static_cast<Flex*>(content.addChild(std::move(owned)));
      auto top = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * scale, .fillWidth = true});
      top->setPadding(Tokens::spaceP16 * scale, 0.0F);
      if (hero.glyph == "alert-triangle") {
        top->addChild(rows::symbol(hero.glyph, Tokens::spaceP24 * scale, ColorRole::Label2));
      }
      auto copy = ui::column({.align = FlexAlign::Start, .flexGrow = 1.0F});
      copy->addChild(ui::label({
          .text = std::move(hero.title),
          .fontSize = Tokens::typeTitle3.size * scale,
          .fontWeight = FontWeight::SemiBold,
          .color = colorSpecFromRole(ColorRole::Label1),
          .maxLines = 2,
      }));
      if (!hero.status.empty()) {
        copy->addChild(ui::label({
            .text = std::move(hero.status),
            .fontSize = Style::fontSizeBody * scale,
            .color = colorSpecFromRole(ColorRole::Label2),
            .maxLines = 3,
        }));
      }
      top->addChild(std::move(copy));
      if (hero.action != nullptr) {
        top->addChild(std::move(hero.action));
      }
      card->addChild(std::move(top));
      return card;
    }

    // The technical text of a failure waits behind Details, in the card that names the failure.
    void addDetails(Flex& card, float scale, const std::string& failure, const std::string& text,
                    std::string_view shown, const SoftwareUpdateActions& actions) {
      if (text.empty()) {
        return;
      }
      const bool open = shown == failure;
      auto line = rows::row(scale);
      line->addChild(rows::plainButton(i18n::tr("settings.update.details"), ButtonVariant::Default, scale,
                                       [toggle = actions.toggleDetails, failure] { toggle(failure); }));
      if (open) {
        line->addChild(ui::spacer());
        line->addChild(rows::iconButton("copy", i18n::tr("settings.update.copy"), scale,
                                        [copy = actions.copy, text] { copy(text); }));
      }
      card.addChild(std::move(line));
      if (open) {
        card.addChild(ui::label({.text = text, .fontSize = Style::fontSizeCaption * scale,
                                 .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 20}));
      }
    }

    std::string checkingText(const SoftwareUpdateService& service) {
      std::string names;
      for (const auto& source : service.sources()) {
        if (source.state == "checking") {
          names += (names.empty() ? "" : ", ") + sourceName(source.name);
        }
      }
      return names;
    }

    std::unique_ptr<Flex> caption(std::string_view text, float scale) {
      auto r = rows::row(scale);
      r->addChild(ui::label({.text = std::string(text), .fontSize = Style::fontSizeCaption * scale,
                             .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 3, .flexGrow = 1.0F}));
      return r;
    }

    // "1:r15209.g6451e8bb8-1" -> "r15209", "0.5.2-1" -> "0.5.2": no epoch, commit hash or package release.
    std::string shortVersion(std::string_view version) {
      if (const auto colon = version.find(':'); colon != std::string_view::npos) {
        version.remove_prefix(colon + 1);
      }
      version = version.substr(0, version.rfind('-'));
      // A git build ("r15209.g6451e8bb8"): the commit hash means nothing to the user.
      if (version.starts_with('r')) {
        version = version.substr(0, version.find('.'));
      }
      return std::string(version);
    }

    // Apps whose newer version wants more than the one here: each waits for its own yes.
    void addAppsAsking(Flex& content, float scale, const SoftwareUpdateService& service,
                       const SoftwareUpdateActions& actions) {
      if (service.appsAsking().empty()) {
        return;
      }
      content.addChild(pieces::heading(i18n::tr("settings.update.apps-ask.title"), scale));
      for (const SoftwareUpdateAsk& ask : service.appsAsking()) {
        std::unique_ptr<Node> action;
        if (ask.allowed) {
          action = ui::spinner({.spinnerSize = Tokens::sizeSymbolInline * scale, .spinning = true});
        } else {
          action = rows::plainButton(
              i18n::tr("settings.update.apps-ask.allow"), ButtonVariant::Default, scale,
              [allow = actions.allowApp, id = ask.id] { allow(id); }
          );
        }
        // The text names all of it, however long.
        content.addChild(
            pieces::app(
                rows::symbol("shield", Tokens::spaceP20 * scale, ColorRole::Label2), ask.name, std::move(action),
                ui::label({
                    .text = i18n::tr("settings.update.apps-ask.wants", "what", app_access::all(ask.wants)),
                    .fontSize = Style::fontSizeCaption * scale,
                    .color = colorSpecFromRole(ColorRole::Label2),
                    .maxLines = 0,
                }),
                scale
            )
        );
      }
      content.addChild(pieces::note(i18n::tr("settings.update.apps-ask.note"), scale));
    }

    // Above the updates that wait, so each keeps its own button. A run comes first: a restart would wait for it.
    void
    addRestart(Flex& content, float scale, const SoftwareUpdateService& service, const SoftwareUpdateActions& actions) {
      if (!service.restartNeeded() || service.runState() == RunState::Running) {
        return;
      }
      addUpdateCard(
          content,
          {.glyph = "refresh",
           .on = true,
           .title = i18n::tr("settings.update.restart-needed"),
           .status = service.restartReason(),
           .action =
               rows::plainButton(i18n::tr("settings.update.restart"), ButtonVariant::Primary, scale, actions.restart)},
          scale
      );
    }

    void addHero(Flex& content, float scale, const SoftwareUpdateService& service, std::string_view shown,
                 const SoftwareUpdateActions& actions) {
      // Update Now installs the System, Andromeda and Apps updates.
      const std::size_t count =
          groupCount(service, "system") + groupCount(service, "andromeda") + groupCount(service, "apps");
      const std::uint64_t bytes =
          groupBytes(service, "system") + groupBytes(service, "andromeda") + groupBytes(service, "apps");
      const SoftwareUpdateSource* system = service.source("system");
      rows::Hero hero;
      hero.glyph = "download";
      std::unique_ptr<Flex> progress;
      // What Details shows under the hero, when it reports a failure.
      std::string failure;
      std::string technical;
      switch (service.runState()) {
      case RunState::Running: {
        hero.on = true;
        hero.title = i18n::tr("settings.update.running");
        hero.status = service.stage().empty()
            ? i18n::tr("settings.update.preparing")
            : std::format("{} {}", i18n::tr("settings.update.stage." + service.stage()), service.stagePackage());
        progress = rows::row(scale);
        auto bar = std::make_unique<ProgressBar>();
        bar->setProgress(static_cast<float>(service.percent()) / 100.0F);
        bar->setSize(0.0F, Tokens::spaceP4 * scale);
        bar->setFlexGrow(1.0F);
        progress->addChild(std::move(bar));
        break;
      }
      case RunState::NeedsChoice:
        hero.title = i18n::tr("settings.update.needs-choice");
        hero.status = i18n::tr("settings.update.needs-choice-detail");
        if (service.canInstall()) {
          auto buttons = ui::row({.align = FlexAlign::Center, .gap = Style::spaceSm * scale});
          buttons->addChild(rows::plainButton(i18n::tr("settings.update.check"), ButtonVariant::Default, scale,
                                              actions.check));
          buttons->addChild(rows::plainButton(i18n::tr("settings.update.accept"), ButtonVariant::Primary, scale,
                                              actions.accept));
          hero.action = std::move(buttons);
        } else {
          hero.action = rows::plainButton(i18n::tr("settings.update.check"), ButtonVariant::Default, scale,
                                          actions.check);
        }
        break;
      case RunState::Failed:
        // A refused Andromeda-only update leaves the system update as the way forward: show it as available.
        if (!service.needsSystemFirst()) {
          const SoftwareUpdateError& error = service.resultFailure();
          const Plain text = plain(updateProblem(error.name, error.message), "settings.update.failed");
          hero.glyph = "alert-triangle";
          hero.title = text.title;
          hero.status = service.partlyUpdated() ? i18n::tr("settings.update.partly-updated") : text.body;
          failure = "run";
          technical = technicalText(error);
          hero.action = rows::plainButton(i18n::tr("settings.update.try-again"), ButtonVariant::Primary, scale,
                                          actions.retry);
          break;
        }
        [[fallthrough]];
      case RunState::Done:
      case RunState::Idle:
        if (service.checking()) {
          hero.title = i18n::tr("settings.update.checking");
          hero.status = checkingText(service);
          hero.action = ui::spinner({.spinnerSize = Tokens::sizeSymbol * scale, .spinning = true});
        } else if (!service.checkError().empty() || !service.available()) {
          const SoftwareUpdateError error = service.checkError().empty() ? SoftwareUpdateError{} : service.checkFailure();
          const Plain text = plain(
              service.checkError().empty() ? UpdateProblem::ServiceUnavailable
                                           : updateProblem(error.name, error.message),
              "settings.update.check-failed"
          );
          hero.glyph = "alert-triangle";
          hero.title = text.title;
          hero.status = text.body;
          failure = "check";
          technical = technicalText(error);
          hero.action =
              rows::plainButton(i18n::tr("settings.update.try-again"), ButtonVariant::Primary, scale, actions.check);
        } else if (service.lastCheck() <= 0) {
          hero.title = i18n::tr("settings.update.never-checked");
          hero.action = rows::plainButton(i18n::tr("settings.update.check"), ButtonVariant::Primary, scale, actions.check);
        } else if (count == 0 && failed(system)) {
          const Plain text =
              plain(updateProblem({}, system->message), "settings.update.check-failed", failureText(*system));
          hero.glyph = "alert-triangle";
          hero.title = text.title;
          hero.status = text.body;
          failure = "error:system";
          technical = system->message;
          hero.action =
              rows::plainButton(i18n::tr("settings.update.try-again"), ButtonVariant::Primary, scale, actions.check);
        } else if (count == 0) {
          hero.glyph = "check";
          hero.title = i18n::tr("settings.update.up-to-date");
          hero.status = lastCheckText(service.lastCheck());
          hero.action = rows::plainButton(i18n::tr("settings.update.check"), ButtonVariant::Default, scale,
                                          actions.check);
        } else {
          hero.on = true;
          hero.title = i18n::tr("settings.update.available", "count", std::to_string(count), "size", sizeText(bytes));
          const bool kernel = std::ranges::any_of(service.updates(), [](const SoftwareUpdate& u) {
            return u.group == "system" && (u.name == "linux" || u.name.starts_with("linux-") || u.name == "mesa");
          });
          hero.status = kernel ? i18n::tr("settings.update.restart-after") : lastCheckText(service.lastCheck());
          // A listed update can be stale (an install or a sync outside Settings): Check stays beside the actions.
          auto buttons = ui::row({.align = FlexAlign::Center, .gap = Style::spaceSm * scale});
          buttons->addChild(rows::plainButton(i18n::tr("settings.update.check"), ButtonVariant::Default, scale,
                                              actions.check));
          // The news gate blocks only the System group, but Update Now runs System; wait for "I have read".
          if (service.tonight()) {
            hero.status = i18n::tr("settings.update.tonight-scheduled");
            buttons->addChild(rows::plainButton(i18n::tr("settings.update.tonight-cancel"), ButtonVariant::Default,
                                                scale, [schedule = actions.scheduleTonight] { schedule(false); }));
          } else if (service.canInstall()) {
            const bool blocked = service.newsBlocksSystem();
            if (!blocked) {
              buttons->addChild(rows::plainButton(i18n::tr("settings.update.tonight"), ButtonVariant::Default, scale,
                                                  [schedule = actions.scheduleTonight] { schedule(true); }));
            }
            auto now = rows::plainButton(i18n::tr("settings.update.update-now"), ButtonVariant::Primary, scale,
                                         actions.upgrade);
            static_cast<Button*>(now.get())->setEnabled(!blocked);
            buttons->addChild(std::move(now));
            if (blocked) {
              const auto* news = service.source("news");
              hero.status = service.news().empty() && failed(news)
                  ? i18n::tr("settings.update.news-unknown", "reason", failureText(*news))
                  : i18n::tr("settings.update.news-first");
            }
            if (service.needsSystemFirst()) {
              hero.status = i18n::tr("settings.update.needs-system");
            }
          }
          hero.action = std::move(buttons);
        }
        break;
      }
      Flex* heroCard = addUpdateCard(content, std::move(hero), scale);
      if (progress != nullptr) {
        heroCard->addChild(std::move(progress));
      }
      addDetails(*heroCard, scale, failure, technical, shown, actions);
      if (service.runState() == RunState::NeedsChoice) {
        Flex* card = rows::addCard(content, scale);
        for (const auto& question : service.questions()) {
          card->addChild(caption(question, scale));
        }
        addSettingsRowSeparators(*card, scale);
      }
      addAppsAsking(content, scale, service, actions);
      if (const SoftwareUpdateError& error = service.appsFailure(); !error.name.empty()) {
        Flex* card = rows::addCard(content, scale);
        const UpdateProblemText text = updateProblemText(updateProblem(error.name, error.message));
        (void)rows::addTwoLineRow(*card, "alert-triangle", i18n::tr("settings.update.apps-failed"),
                                  i18n::tr(text.body), scale);
        addDetails(*card, scale, "apps", error.message, shown, actions);
      }
    }

    // Every source has its own tile, always: how many updates it has, that it is up to date, or why it failed.
    void addSources(Flex& content, float scale, const SoftwareUpdateService& service, const SoftwareUpdateActions& actions) {
      if (service.sources().empty()) {
        return;
      }
      Flex& tiles = group::add(content, i18n::tr("settings.update.sources"), scale);
      static constexpr std::array<std::pair<std::string_view, std::string_view>, 7> kRows{{
          {"andromeda", "sparkles"}, {"system", "package"}, {"apps", "apps"}, {"snaps", "apps"}, {"firmware", "cpu"},
          {"news", "news"}, {"held", "lock"},
      }};
      for (const auto& [group, glyph] : kRows) {
        const std::size_t count = groupCount(service, group);
        const SoftwareUpdateSource* source = service.source(group == "held" ? "system" : sourceOf(group));
        if (source == nullptr || (group == "held" && count == 0)) {
          continue;
        }
        const std::string name = sourceName(group);
        const auto open = [open = actions.openDetail, name](std::string what) {
          return [open, name, what = std::move(what)] { open(name, what); };
        };
        const auto add = [&](std::string_view sign, std::unique_ptr<Node> action, std::string state) {
          auto row = group::row(name, std::move(action), scale, std::move(state));
          lead(*row, sign, scale);
          tiles.addChild(std::move(row));
        };
        if (failed(source)) {
          add("alert-triangle", rows::chevronButton(name, scale, open("error:" + source->name)), failureText(*source));
        } else if (source->state == "checking" || (group == "apps" && service.appsUpdating())) {
          add(glyph, ui::spinner({.spinnerSize = Tokens::sizeSymbolInline * scale, .spinning = true}),
              i18n::tr(source->state == "checking" ? "settings.update.source-checking" : "settings.update.updating"));
        } else if (group == "news") {
          add(glyph, nullptr,
              i18n::tr(service.news().empty() ? "settings.update.news-none" : "settings.update.news-unread"));
        } else if (count == 0) {
          add(glyph, nullptr, i18n::tr("settings.update.source-current"));
        } else {
          auto acts = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale});
          // Andromeda's packages can be updated alone, without the distribution's news gate.
          if (group == "andromeda" && service.canInstall() && service.runState() != RunState::Running) {
            acts->addChild(
                rows::plainButton(
                    i18n::tr("settings.update.andromeda-update"), ButtonVariant::Default, scale,
                    actions.upgradeAndromeda
                )
            );
          }
          acts->addChild(rows::chevronButton(name, scale, open(std::string(group))));
          // Held packages (kept back, phased, IgnorePkg) are not downloaded, so their tile has no size.
          add(glyph, std::move(acts),
              group == "held" ? i18n::trp("settings.update.packages", static_cast<long>(count))
                              : i18n::tr(
                                    "settings.update.group-count", "count",
                                    i18n::trp("settings.update.packages", static_cast<long>(count)), "size",
                                    sizeText(groupBytes(service, group))
                                ));
        }
      }
      group::rule(tiles, scale);
      if (groupCount(service, "firmware") > 0) {
        content.addChild(pieces::note(i18n::tr("settings.update.firmware-note"), scale));
      }
    }

    void addHistory(Flex& content, float scale, const SoftwareUpdateService& service, const SoftwareUpdateActions& actions) {
      if (service.history().empty()) {
        return;
      }
      constexpr std::size_t kShown = 6;
      Flex& runs = group::add(content, i18n::tr("settings.update.history"), scale);
      for (const auto& entry : service.history() | std::views::take(kShown)) {
        std::string when = dateText(entry.time);
        auto open = [open = actions.openDetail, when, time = entry.time] {
          open(when, "history:" + std::to_string(time));
        };
        when[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(when[0])));
        runs.addChild(group::link(
            std::move(when), i18n::trp("settings.update.packages", static_cast<long>(entry.packages.size())), scale,
            std::move(open)
        ));
      }
      group::rule(runs, scale);
    }

    void addPackages(Flex& content, float scale, const std::vector<SoftwareUpdate>& updates) {
      Flex* card = rows::addCard(content, scale);
      for (const SoftwareUpdate& update : updates) {
        std::string from = shortVersion(update.oldVersion);
        std::string to = shortVersion(update.newVersion);
        if (from == to) {
          // Only the part that shortVersion drops changed.
          from = update.oldVersion;
          to = update.newVersion;
        }
        rows::addValueRow(*card, update.name, from.empty() ? to : std::format("{} → {}", from, to), scale);
      }
      addSettingsRowSeparators(*card, scale);
    }

    void addDetail(Flex& content, float scale, const SoftwareUpdateService& service, std::string_view detail,
                   std::string_view shown, const SoftwareUpdateActions& actions) {
      if (detail.starts_with("history:")) {
        for (const auto& entry : service.history()) {
          if (std::to_string(entry.time) == detail.substr(8)) {
            addPackages(content, scale, entry.packages);
          }
        }
        return;
      }
      if (!detail.starts_with("error:")) {
        std::vector<SoftwareUpdate> updates;
        std::ranges::copy_if(service.updates(), std::back_inserter(updates),
                             [detail](const SoftwareUpdate& u) { return u.group == detail; });
        addPackages(content, scale, updates);
        return;
      }
      const SoftwareUpdateSource* source = service.source(detail.substr(6));
      if (!failed(source)) {
        Flex* card = rows::addCard(content, scale);
        card->addChild(rows::labelRow(
            source != nullptr && source->state == "checking" ? "refresh" : "check",
            i18n::tr(source != nullptr && source->state == "checking" ? "settings.update.source-checking"
                                                                       : "settings.update.source-works"),
            scale
        ));
        return;
      }
      const Plain text =
          plain(updateProblem({}, source->message), "settings.update.check-failed", failureText(*source));
      Flex* card = addUpdateCard(
          content,
          {.glyph = "alert-triangle", .title = text.title, .status = text.body,
           .action = rows::plainButton(i18n::tr("settings.update.try-again"), ButtonVariant::Primary, scale,
                                       actions.check)},
          scale
      );
      addDetails(*card, scale, "error:" + source->name, source->message, shown, actions);
      rows::addFootnote(*card, lastCheckText(source->finished), scale);
    }

  } // namespace

  Flex* addUpdateNews(
      Flex& content, float scale, const SoftwareUpdateService& service, const SoftwareUpdateActions& actions
  ) {
    // Only Arch's news asks for something to be done first. Ubuntu's are its security notices, which the update brings.
    if (service.news().empty() || !service.newsBlocksSystem()) {
      return nullptr;
    }
    const auto& item = service.news().front();
    Flex* card = rows::addCard(content, scale);
    auto top = rows::row(scale);
    top->addChild(rows::symbol("alert-triangle", Tokens::sizeSymbol * scale, ColorRole::Label2));
    auto copy = ui::column({.align = FlexAlign::Start, .flexGrow = 1.0F});
    copy->addChild(makeLabel(i18n::tr("settings.update.news-title"), Style::fontSizeBody * scale,
                             colorSpecFromRole(ColorRole::Label1), FontWeight::SemiBold));
    copy->addChild(makeLabel(item.title, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::Label2)));
    top->addChild(std::move(copy));
    top->addChild(rows::plainButton(i18n::tr("settings.update.news-open"), ButtonVariant::Default, scale,
                                    [open = actions.openLink, link = item.link] { open(link); }));
    if (service.canInstall()) {
      top->addChild(rows::plainButton(i18n::tr("settings.update.news-read"), ButtonVariant::Primary, scale,
                                      actions.markNewsRead));
    }
    card->addChild(std::move(top));
    return card;
  }

  void addSoftwareUpdate(
      Flex& content, float scale, const SoftwareUpdateService* service, std::string_view detail,
      std::string_view shownDetails, const std::vector<std::pair<std::string, std::string>>& hookFailures,
      bool checkDaily, bool options, const SoftwareUpdateActions& actions
  ) {
    if (service == nullptr) {
      if (!options) {
        const UpdateProblemText text = updateProblemText(UpdateProblem::ServiceUnavailable);
        rows::addEmptyState(content, "download", i18n::tr(text.title), scale, i18n::tr(text.body));
      }
      return;
    }
    if (!detail.empty()) {
      if (!options) {
        addDetail(content, scale, *service, detail, shownDetails, actions);
      }
      return;
    }
    if (!options) {
      addRestart(content, scale, *service, actions);
      addHero(content, scale, *service, shownDetails, actions);
      addUpdateNews(content, scale, *service, actions);
      return;
    }
    auto card = group::card(scale);
    const auto channel = service->channel();
    if (channel == SoftwareUpdateChannel::Other) {
      card->addChild(group::row(
          i18n::tr("settings.update.channel"), rows::valueText(i18n::tr("settings.update.channel-own"), scale), scale
      ));
    } else {
      const bool stable = channel == SoftwareUpdateChannel::Stable;
      card->addChild(group::row(
          i18n::tr("settings.update.channel"),
          ui::segmented({
              .options = std::vector<ui::SegmentedOption>{
                  {.label = i18n::tr("settings.update.channel-stable")},
                  {.label = i18n::tr("settings.update.channel-early")},
              },
              .selectedIndex = stable ? std::size_t{0} : std::size_t{1},
              .scale = scale,
              .enabled = service->canInstall() && !service->changingChannel() && service->runState() != RunState::Running,
              .onChange = [set = actions.setChannel](std::size_t index) {
                set(index == 0 ? SoftwareUpdateChannel::Stable : SoftwareUpdateChannel::Early);
              },
          }),
          scale, i18n::tr(stable ? (service->waitingForStable() ? "settings.update.channel-catch-up"
                                                              : "settings.update.channel-stable-note")
                                 : "settings.update.channel-early-note")
      ));
    }
    card->addChild(group::row(
        i18n::tr("settings.update.check-daily"),
        ui::toggle({.checked = checkDaily, .scale = scale, .onChange = actions.setCheckDaily}), scale,
        i18n::tr("settings.update.check-daily-note")
    ));
    const std::string& snapshots = service->snapshots();
    card->addChild(group::row(
        i18n::tr("settings.update.snapshots"),
        rows::valueText(snapshots.empty() ? i18n::tr("settings.update.snapshots-off") : snapshots, scale), scale
    ));
    group::rule(*card, scale);
    content.addChild(std::move(card));
    addSources(content, scale, *service, actions);
    addHistory(content, scale, *service, actions);
    if (!hookFailures.empty()) {
      Flex& hooks = group::add(content, i18n::tr("settings.update.hooks"), scale);
      for (const auto& [event, script] : hookFailures) {
        hooks.addChild(group::row(
            script, rows::valueText(i18n::tr("settings.update.hook-failed", "event", event), scale), scale
        ));
      }
      group::rule(hooks, scale);
    }
  }

} // namespace settings
