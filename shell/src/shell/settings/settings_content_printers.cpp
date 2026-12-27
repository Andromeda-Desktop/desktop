#include "shell/settings/settings_content_printers.h"

#include "i18n/i18n.h"
#include "printing/print_settings.h"
#include "render/scene/accessible.h"
#include "shell/settings/printers_model.h"
#include "shell/settings/settings_group.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_row_pieces.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_selection_style.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <format>
#include <iterator>
#include <string_view>
#include <utility>

namespace settings {
  namespace {

    using namespace page_rows;

    constexpr std::size_t kJobsOnPage = 5;

    std::string text(std::string_view key) { return i18n::tr("settings.printers." + std::string(key)); }

    // Detail ids carry the name for the title and the queue to find the printer again.
    std::string detailId(const PrinterInfo& p) { return "printer:" + p.label + "\t" + p.name; }

    std::string statusText(const PrinterInfo& p) {
      if (p.paused) {
        const bool ownReason = !p.reason.empty() && p.reason != "Paused";
        return ownReason ? i18n::tr("settings.printers.paused-because", "reason", p.reason) : text("paused");
      }
      switch (p.state) {
      case PrinterState::Ready:
        return text("ready");
      case PrinterState::Printing:
        return text("printing");
      case PrinterState::NeedsAttention:
        return p.reason.empty() ? text("attention") : p.reason;
      case PrinterState::Offline:
        return text("offline");
      }
      return {};
    }

    std::string jobText(const JobInfo& job) {
      switch (job.state) {
      case JobState::Printing:
        return job.pagesDone > 0 ? i18n::tr("settings.printers.job-page", "page", std::to_string(job.pagesDone + 1))
                                 : text("printing");
      case JobState::Stopped:
        return text("job-held");
      default:
        return text("job-waiting");
      }
    }

    std::unique_ptr<Node> resumeButton(const PrinterInfo& p, const SettingsPrintersContext& ctx) {
      return plainButton(text("resume"), ButtonVariant::Primary, ctx.scale, [model = ctx.model, name = p.name] {
        model->act(name, [name] { return resumePrinter(name); });
      });
    }

    std::vector<JobInfo> jobsOf(const PrintersModel& model, const std::string& printer) {
      std::vector<JobInfo> out;
      std::ranges::copy_if(model.jobs(), std::back_inserter(out), [&](const JobInfo& job) {
        return job.printer == printer;
      });
      return out;
    }

    // A printer in the list: what it is used for or has waiting under its name, how it is doing at the end.
    std::unique_ptr<Flex> printerRow(const PrinterInfo& p, const SettingsPrintersContext& ctx) {
      const float scale = ctx.scale;
      const std::string* error = ctx.model->error(p.name);
      const std::size_t waiting = jobsOf(*ctx.model, p.name).size();
      std::string under = p.isDefault ? text("default") : std::string{};
      if (waiting > 0) {
        under += (under.empty() ? "" : " · ")
            + i18n::tr("settings.printers.waiting", "count", std::to_string(waiting));
      }
      auto end = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * scale});
      end->addChild(
          ui::label({
              .text = error != nullptr ? *error : statusText(p),
              .fontSize = Style::fontSizeBody * scale,
              .color = colorSpecFromRole(
                  error != nullptr                              ? ColorRole::DangerText
                      : p.state == PrinterState::NeedsAttention ? ColorRole::WarningText
                      : p.state == PrinterState::Offline        ? ColorRole::Label3
                                                                : ColorRole::Success
              ),
              .maxWidth = 260.0F * scale,
              .maxLines = 2,
          })
      );
      if (p.paused) {
        end->addChild(resumeButton(p, ctx));
      }
      end->addChild(chevronButton(p.label, scale, [open = ctx.openDetail, id = detailId(p)] { open(id); }));
      auto row = group::row(p.label, std::move(end), scale, std::move(under));
      lead(*row, "printer", scale);
      return row;
    }

    // `printer` names where it prints, for a list that holds more than one printer's.
    std::unique_ptr<Flex> jobLine(const JobInfo& job, std::string_view printer, const SettingsPrintersContext& ctx) {
      const float scale = ctx.scale;
      auto line = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * scale, .fillWidth = true});
      line->setMinHeight(Tokens::sizeRow * scale);
      line->addChild(
          ui::label({
              .text = job.title,
              .fontSize = Style::fontSizeBody * scale,
              .color = colorSpecFromRole(ColorRole::Label1),
              .maxLines = 1,
              .ellipsize = TextEllipsize::End,
              .flexGrow = 1.0F,
          })
      );
      std::string state = jobText(job);
      if (!printer.empty()) {
        state = std::format("{} · {}", printer, state);
      }
      line->addChild(pieces::amountWord(std::move(state), scale));
      line->addChild(iconButton(
          "close", i18n::tr("settings.printers.cancel-named", "name", job.title), scale,
          [model = ctx.model, queue = job.printer, id = job.id] { model->cancelJob(queue, id); }
      ));
      return line;
    }

    std::unique_ptr<Flex> jobList(const std::vector<JobInfo>& jobs, const SettingsPrintersContext& ctx) {
      auto list = ui::column({.align = FlexAlign::Stretch, .fillWidth = true});
      for (const JobInfo& job : jobs) {
        list->addChild(jobLine(job, {}, ctx));
      }
      return list;
    }

    // The first jobs of all the printers; each printer's own page has the rest.
    std::unique_ptr<Flex> allJobs(const SettingsPrintersContext& ctx) {
      const auto& jobs = ctx.model->jobs();
      const auto& printers = ctx.model->printers();
      auto list = ui::column({.align = FlexAlign::Stretch, .fillWidth = true});
      for (std::size_t i = 0; i < std::min(jobs.size(), kJobsOnPage); ++i) {
        const auto it = std::ranges::find(printers, jobs[i].printer, &PrinterInfo::name);
        const bool named = printers.size() > 1 && it != printers.end();
        list->addChild(jobLine(jobs[i], named ? std::string_view(it->label) : std::string_view{}, ctx));
      }
      if (jobs.size() > kJobsOnPage) {
        list->addChild(
            pieces::note(
                i18n::tr("settings.printers.more-jobs", "count", std::to_string(jobs.size() - kJobsOnPage)), ctx.scale
            )
        );
      }
      return list;
    }

    void addPaper(Flex& card, const PrinterInfo& p, const SettingsPrintersContext& ctx) {
      const float scale = ctx.scale;
      PrintersModel* model = ctx.model;
      if (!p.media.empty()) {
        std::vector<std::string> labels;
        std::ranges::transform(p.media, std::back_inserter(labels), mediaLabel);
        const auto it = std::ranges::find(p.media, p.defaultMedia);
        card.addChild(group::row(
            text("paper"),
            ui::select({
                .options = std::move(labels),
                .selectedIndex =
                    it == p.media.end() ? std::optional<std::size_t>{} : std::size_t(it - p.media.begin()),
                .fontSize = Style::fontSizeBody * scale,
                .glyphSize = Tokens::sizeSymbolInline * scale,
                .onSelectionChanged =
                    [model, name = p.name, media = p.media](std::size_t i, std::string_view) {
                      model->act(name, [name, value = media[i]] { return setPrinterDefault(name, "media", value); });
                    },
            }),
            scale
        ));
      }
      if (p.duplex) {
        static constexpr std::array<const char*, 3> kSides = {
            "one-sided", "two-sided-long-edge", "two-sided-short-edge"
        };
        const auto it = std::ranges::find(kSides, p.defaultSides);
        card.addChild(group::row(
            text("two-sided"),
            ui::segmented({
                .options =
                    std::vector<ui::SegmentedOption>{
                        {.label = text("sides-off")}, {.label = text("sides-long")}, {.label = text("sides-short")}
                    },
                .selectedIndex = it == kSides.end() ? 0 : std::size_t(it - kSides.begin()),
                .scale = scale,
                .onChange =
                    [model, name = p.name](std::size_t i) {
                      model->act(name, [name, i] { return setPrinterDefault(name, "sides", kSides[i]); });
                    },
            }),
            scale
        ));
      }
    }

    void addDetail(Flex& content, const SettingsPrintersContext& ctx) {
      const float scale = ctx.scale;
      PrintersModel* model = ctx.model;
      const auto tab = ctx.detail.find('\t');
      const std::string name = tab == std::string::npos ? std::string{} : ctx.detail.substr(tab + 1);
      const auto& printers = model->printers();
      const auto it = std::ranges::find(printers, name, &PrinterInfo::name);
      if (it == printers.end()) {
        addEmptyState(content, "printer-off", text("gone"), scale);
        return;
      }
      const PrinterInfo& p = *it;

      const std::string* error = model->error(p.name);
      Flex& about = group::add(
          content, error != nullptr ? *error : statusText(p), scale, p.paused ? resumeButton(p, ctx) : nullptr
      );
      about.addChild(group::row(text("address"), valueText(p.uri, scale), scale));
      if (!p.location.empty()) {
        about.addChild(group::row(text("place"), valueText(p.location, scale), scale));
      }
      if (!p.colour) {
        about.addChild(group::row(text("colour"), valueText(text("mono-only"), scale), scale));
      }
      group::rule(about, scale);

      auto use = group::card(scale);
      use->addChild(group::row(
          text("default-printer"),
          ui::toggle({
              .checked = model->defaultWanted(p),
              .scale = scale,
              .onChange = [model, name](bool on) { model->setDefault(name, on); },
          }),
          scale
      ));
      use->addChild(group::row(
          text("test-page"),
          group::button(
              text("print"), ButtonVariant::Default, scale,
              [model, name] { model->act(name, [name] { return printTestPage(name); }); }
          ),
          scale
      ));
      addPaper(*use, p, ctx);
      group::rule(*use, scale);
      content.addChild(std::move(use));

      const std::vector<JobInfo> jobs = jobsOf(*model, p.name);
      auto acts = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale});
      if (jobs.size() > 1) {
        acts->addChild(group::button(text("cancel-all"), ButtonVariant::Default, scale, [model, name] {
          model->act(name, [name] { return cancelAllJobs(name); });
        }));
      }
      if (!p.paused) {
        acts->addChild(group::button(text("pause"), ButtonVariant::Default, scale, [model, name] {
          model->act(name, [name] { return pausePrinter(name); });
        }));
      }
      content.addChild(
          pieces::titled(
              text("queue"), jobs.empty() ? pieces::note(text("no-jobs"), scale) : jobList(jobs, ctx), scale,
              pieces::Room::Full, std::move(acts)
          )
      );

      auto remove = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::End, .fillWidth = true});
      remove->addChild(group::button(text("remove"), ButtonVariant::Destructive, scale, [model, name, back = ctx.back] {
        model->act(name, [name] { return removePrinter(name); }, back);
      }));
      content.addChild(std::move(remove));
    }

    // The one being set up, or why that failed.
    std::unique_ptr<Flex> addingRow(const PrintersModel::Adding& adding, const SettingsPrintersContext& ctx) {
      const float scale = ctx.scale;
      std::unique_ptr<Node> end;
      if (adding.error) {
        end = group::button(text("retry"), ButtonVariant::Default, scale, [model = ctx.model, found = adding.printer] {
          (void)model->add(found);
        });
      } else {
        end = ui::spinner({.spinnerSize = Tokens::sizeSymbolInline * scale, .spinning = true});
      }
      auto row = group::row(
          adding.printer.label, std::move(end), scale, adding.error ? *adding.error : text("adding")
      );
      lead(*row, "printer", scale);
      return row;
    }

    // What the network shows, ready to add, then adding one by its address.
    void addNearby(Flex& content, const SettingsPrintersContext& ctx) {
      const float scale = ctx.scale;
      PrintersModel* model = ctx.model;
      const bool looking = model->discovery() == PrintersModel::Discovery::Running;
      std::unique_ptr<Node> trailing;
      if (looking) {
        trailing = ui::spinner({.spinnerSize = Tokens::sizeSymbolInline * scale, .spinning = true});
      } else {
        trailing = iconButton("refresh", text("scan"), scale, [model] { model->discover(); });
      }
      Flex& card = group::add(content, text("add-printer"), scale, std::move(trailing));
      const bool busy = model->adding() && !model->adding()->error;
      for (const FoundPrinter& found : model->nearby()) {
        const std::string name = i18n::tr("settings.printers.add-named", "name", found.label);
        auto add = ui::button({
            .text = text("add"),
            .fontSize = Style::fontSizeBody * scale,
            .enabled = !busy,
            .variant = ButtonVariant::Default,
            .minHeight = Tokens::sizeControlS * scale,
            .paddingV = 0.0F,
            .paddingH = Tokens::spaceP16 * scale,
            .radius = Tokens::sizeControlS * scale * 0.5F,
            .onClick = [model, found] { (void)model->add(found); },
            .configure =
                [&name](Button& button) {
                  button.setAccessible({.role = AccessibleRole::Button, .name = name, .actionName = "press"});
                },
        });
        auto row = group::row(found.label, std::move(add), scale, text("found"));
        lead(*row, "printer", scale);
        card.addChild(std::move(row));
      }
      if (model->nearby().empty()) {
        card.addChild(group::row(text(looking ? "looking" : "none-found"), nullptr, scale));
      }
      card.addChild(group::row(
          text("add-by-address"), chevronButton(text("add-by-address"), scale, ctx.addByAddress, "plus"), scale
      ));
      group::rule(card, scale);
      content.addChild(pieces::note(text("driverless"), scale));
    }

  } // namespace

  void addSettingsPrinters(Flex& content, const SettingsPrintersContext& ctx) {
    const float scale = ctx.scale;
    PrintersModel* model = ctx.model;
    model->show();
    if (model->service() == PrintersModel::Service::Unknown) {
      return;
    }
    if (ctx.detail.starts_with("printer:")) {
      addDetail(content, ctx);
      return;
    }
    if (model->service() == PrintersModel::Service::Missing) {
      content.addChild(pieces::note(text("unavailable"), scale));
      return;
    }

    auto printers = group::card(scale);
    for (const PrinterInfo& p : model->printers()) {
      printers->addChild(printerRow(p, ctx));
    }
    if (const auto& adding = model->adding()) {
      printers->addChild(addingRow(*adding, ctx));
    }
    if (printers->children().empty()) {
      content.addChild(pieces::note(text("no-printers-hint"), scale));
    } else {
      group::rule(*printers, scale);
      content.addChild(std::move(printers));
    }
    if (!model->jobs().empty()) {
      content.addChild(pieces::titled(text("queue"), allJobs(ctx), scale));
    }
    addNearby(content, ctx);
  }

} // namespace settings
