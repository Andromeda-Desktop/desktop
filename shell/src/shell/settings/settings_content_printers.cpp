#include "shell/settings/settings_content_printers.h"

#include "i18n/i18n.h"
#include "printing/print_settings.h"
#include "render/scene/accessible.h"
#include "shell/settings/printers_model.h"
#include "shell/settings/settings_page_rows.h"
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

    TOKENS_LIVE(kStatusDotSize, Tokens::componentListStatusDot);
    constexpr std::size_t kJobsOnPage = 5;

    std::string text(std::string_view key) { return i18n::tr("settings.printers." + std::string(key)); }

    // Detail ids carry the name for the title and the queue to find the printer again.
    std::string detailId(const PrinterInfo& p) { return "printer:" + p.label + "\t" + p.name; }

    ColorRole dotRole(const PrinterInfo& p) {
      if (p.state == PrinterState::NeedsAttention) {
        return ColorRole::Warning;
      }
      return p.state == PrinterState::Offline ? ColorRole::Label3 : ColorRole::Success;
    }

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

    std::unique_ptr<Node> printerSymbol(float scale, ColorRole role) {
      return symbol("printer", Tokens::spaceP20 * scale, role);
    }

    std::unique_ptr<Flex> quietLine(std::string words, float scale, ColorRole role = ColorRole::Label2) {
      auto line = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale, .fillWidth = true});
      line->setMinHeight(Tokens::sizeControlM * scale);
      line->addChild(
          ui::label({
              .text = std::move(words),
              .fontSize = Style::fontSizeCaption * scale,
              .color = colorSpecFromRole(role),
              .maxLines = 1,
              .ellipsize = TextEllipsize::End,
              .flexGrow = 1.0F,
          })
      );
      return line;
    }

    std::unique_ptr<Node> resumeButton(const PrinterInfo& p, const SettingsPrintersContext& ctx) {
      return plainButton(text("resume"), ButtonVariant::Primary, ctx.scale, [model = ctx.model, name = p.name] {
        model->act(name, [name] { return resumePrinter(name); });
      });
    }

    // How it is doing, or why the last thing asked of it failed.
    std::unique_ptr<Flex> stateLine(const PrinterInfo& p, const SettingsPrintersContext& ctx) {
      const float scale = ctx.scale;
      const std::string* error = ctx.model->error(p.name);
      auto line = quietLine(
          error != nullptr ? *error : statusText(p), scale,
          error != nullptr                              ? ColorRole::DangerText
              : p.state == PrinterState::NeedsAttention ? ColorRole::WarningText
                                                        : ColorRole::Label2
      );
      const float dot = kStatusDotSize * scale;
      line->insertChildAt(
          0, ui::box({.fill = colorSpecFromRole(dotRole(p)), .radius = dot * 0.5F, .width = dot, .height = dot})
      );
      if (p.isDefault) {
        line->addChild(pieces::amountWord(text("default"), scale));
      }
      if (p.paused) {
        line->addChild(resumeButton(p, ctx));
      }
      return line;
    }

    std::vector<JobInfo> jobsOf(const PrintersModel& model, const std::string& printer) {
      std::vector<JobInfo> out;
      std::ranges::copy_if(model.jobs(), std::back_inserter(out), [&](const JobInfo& job) {
        return job.printer == printer;
      });
      return out;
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

    void addPaper(Flex& content, const PrinterInfo& p, const SettingsPrintersContext& ctx) {
      const float scale = ctx.scale;
      PrintersModel* model = ctx.model;
      auto grid = pieces::pairs(scale);
      if (!p.media.empty()) {
        std::vector<std::string> labels;
        std::ranges::transform(p.media, std::back_inserter(labels), mediaLabel);
        const auto it = std::ranges::find(p.media, p.defaultMedia);
        grid->addChild(
            pieces::titled(
                text("paper"),
                ui::select({
                    .options = std::move(labels),
                    .selectedIndex =
                        it == p.media.end() ? std::optional<std::size_t>{} : std::size_t(it - p.media.begin()),
                    .fontSize = Style::fontSizeBody * scale,
                    .glyphSize = Tokens::sizeSymbolInline * scale,
                    .onSelectionChanged =
                        [model, name = p.name, media = p.media](std::size_t i, std::string_view) {
                          model->act(name, [name, value = media[i]] {
                            return setPrinterDefault(name, "media", value);
                          });
                        },
                }),
                scale
            )
        );
      }
      if (p.duplex) {
        static constexpr std::array<const char*, 3> kSides = {
            "one-sided", "two-sided-long-edge", "two-sided-short-edge"
        };
        const auto it = std::ranges::find(kSides, p.defaultSides);
        grid->addChild(
            pieces::titled(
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
            )
        );
      }
      if (!grid->children().empty()) {
        content.addChild(std::move(grid));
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

      auto figures = ui::row({.align = FlexAlign::Start, .gap = Tokens::spaceP16 * scale, .fillWidth = true});
      figures->addChild(pieces::figure(p.uri, text("address"), scale));
      if (!p.location.empty()) {
        figures->addChild(pieces::figure(p.location, text("place"), scale));
      }
      if (!p.colour) {
        figures->addChild(pieces::figure(text("mono-only"), text("colour"), scale));
      }
      const std::string* error = model->error(p.name);
      content.addChild(
          pieces::titled(
              error != nullptr ? *error : statusText(p), std::move(figures), scale, pieces::Room::Full,
              p.paused ? resumeButton(p, ctx) : nullptr
          )
      );

      auto use = pieces::pairs(scale);
      use->addChild(
          pieces::line(
              {}, text("default-printer"),
              ui::toggle({
                  .checked = p.isDefault,
                  .scale = scale,
                  .onChange =
                      [model, name](bool on) {
                        model->act(name, [name, on] { return setDefaultPrinter(on ? name : std::string{}); });
                      },
              }),
              scale
          )
      );
      use->addChild(
          pieces::line(
              {}, text("test-page"),
              plainButton(
                  text("print"), ButtonVariant::Default, scale,
                  [model, name] { model->act(name, [name] { return printTestPage(name); }); }
              ),
              scale
          )
      );
      content.addChild(std::move(use));
      addPaper(content, p, ctx);

      const std::vector<JobInfo> jobs = jobsOf(*model, p.name);
      auto acts = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale});
      if (jobs.size() > 1) {
        acts->addChild(plainButton(text("cancel-all"), ButtonVariant::Default, scale, [model, name] {
          model->act(name, [name] { return cancelAllJobs(name); });
        }));
      }
      if (!p.paused) {
        acts->addChild(plainButton(text("pause"), ButtonVariant::Default, scale, [model, name] {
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
      remove->addChild(plainButton(text("remove"), ButtonVariant::Destructive, scale, [model, name, back = ctx.back] {
        model->act(name, [name] { return removePrinter(name); }, back);
      }));
      content.addChild(std::move(remove));
    }

    // A press adds it.
    std::unique_ptr<Node> foundButton(const FoundPrinter& found, bool enabled, const SettingsPrintersContext& ctx) {
      const float scale = ctx.scale;
      return ui::button({
          .enabled = enabled,
          .contentAlign = ButtonContentAlign::Start,
          .variant = ButtonVariant::Ghost,
          .customPalette = rovingRowPalette(),
          .tooltip = found.uri,
          .minHeight = Tokens::sizeRow * scale,
          .paddingV = 0.0F,
          .paddingH = Tokens::spaceP8 * scale,
          .gap = Tokens::spaceP8 * scale,
          .radius = Style::scaledRadius(Tokens::radiusR8, scale),
          .onClick = [model = ctx.model, found] { (void)model->add(found); },
          .configure =
              [&](Button& button) {
                button.setAccessible({
                    .role = AccessibleRole::Button,
                    .name = i18n::tr("settings.printers.add-named", "name", found.label),
                    .actionName = "press",
                });
                button.addChild(symbol("printer", Tokens::sizeSymbol * scale, ColorRole::Label2));
                button.addChild(
                    ui::label({
                        .text = found.label,
                        .fontSize = Style::fontSizeBody * scale,
                        .color = colorSpecFromRole(ColorRole::Label1),
                        .maxLines = 1,
                        .ellipsize = TextEllipsize::End,
                        .flexGrow = 1.0F,
                    })
                );
                button.addChild(pieces::amountWord(text("add"), scale));
              },
      });
    }

    // The one being set up, or why that failed.
    std::unique_ptr<Flex> addingPiece(const PrintersModel::Adding& adding, const SettingsPrintersContext& ctx) {
      const float scale = ctx.scale;
      auto foot =
          adding.error ? quietLine(*adding.error, scale, ColorRole::DangerText) : quietLine(text("adding"), scale);
      if (adding.error) {
        foot->addChild(
            plainButton(text("retry"), ButtonVariant::Default, scale, [model = ctx.model, found = adding.printer] {
              (void)model->add(found);
            })
        );
      } else {
        foot->addChild(ui::spinner({.spinnerSize = Tokens::sizeSymbolInline * scale, .spinning = true}));
      }
      return pieces::app(
          printerSymbol(scale, ColorRole::Label2), adding.printer.label, nullptr, std::move(foot), scale
      );
    }

    void addNearby(Flex& content, const SettingsPrintersContext& ctx) {
      const float scale = ctx.scale;
      PrintersModel* model = ctx.model;
      const bool looking = model->discovery() == PrintersModel::Discovery::Running;
      auto trailing = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale});
      if (looking) {
        trailing->addChild(ui::spinner({.spinnerSize = Tokens::sizeSymbolInline * scale, .spinning = true}));
      } else {
        trailing->addChild(iconButton("refresh", text("scan"), scale, [model] { model->discover(); }));
      }
      trailing->addChild(plainButton(text("add-by-address"), ButtonVariant::Default, scale, ctx.addByAddress));

      auto grid = pieces::pairs(scale);
      grid->setGap(Tokens::spaceP8 * scale);
      const bool busy = model->adding() && !model->adding()->error;
      for (const FoundPrinter& found : model->nearby()) {
        grid->addChild(foundButton(found, !busy, ctx));
      }
      std::unique_ptr<Flex> body = std::move(grid);
      if (body->children().empty()) {
        body = pieces::note(text(looking ? "looking" : "none-found"), scale);
      }
      content.addChild(pieces::titled(text("nearby"), std::move(body), scale, pieces::Room::Full, std::move(trailing)));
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

    auto printers = pieces::pairs(scale);
    for (const PrinterInfo& p : model->printers()) {
      printers->addChild(
          pieces::app(
              printerSymbol(scale, p.state == PrinterState::Printing ? ColorRole::AccentText : ColorRole::Label2),
              p.label, chevronButton(p.label, scale, [open = ctx.openDetail, id = detailId(p)] { open(id); }),
              stateLine(p, ctx), scale
          )
      );
    }
    if (const auto& adding = model->adding()) {
      printers->addChild(addingPiece(*adding, ctx));
    }
    if (printers->children().empty()) {
      content.addChild(pieces::note(text("no-printers-hint"), scale));
    } else {
      content.addChild(std::move(printers));
    }
    if (!model->jobs().empty()) {
      content.addChild(pieces::titled(text("queue"), allJobs(ctx), scale));
    }
    addNearby(content, ctx);
  }

} // namespace settings
