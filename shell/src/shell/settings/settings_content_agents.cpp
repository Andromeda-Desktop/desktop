#include "shell/settings/settings_content_agents.h"

#include "i18n/i18n.h"
#include "render/scene/accessible.h"
#include "shell/agents/agent_text.h"
#include "shell/settings/agents_model.h"
#include "shell/settings/settings_content_common.h"
#include "shell/settings/settings_group.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_when.h"
#include "time/time_format.h"
#include "tokens/agents.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/image.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <chrono>
#include <format>
#include <optional>
#include <utility>
#include <vector>

namespace settings {
  namespace {

    constexpr std::string_view kDetail = "agent-session:";
    constexpr std::string_view kCommand = "andromeda mcp";
    constexpr std::size_t kSessionsShown = 8;
    constexpr std::size_t kStepsShown = 50;
    const float& kLiveWidth = Tokens::componentAgentsSettingsLiveWidth;
    constexpr float kRowPicture = 56.0F;
    constexpr float kPictureRatio = 300.0F / 480.0F;

    std::string text(std::string_view key) { return i18n::tr("settings.agents-page." + std::string(key)); }

    std::time_t seconds(std::int64_t ms) { return static_cast<std::time_t>(ms / 1000); }

    std::unique_ptr<Label> line(std::string words, float size, ColorRole role, FontWeight weight = FontWeight::Normal) {
      return ui::label({
          .text = std::move(words),
          .fontSize = size,
          .fontWeight = weight,
          .fontFeatures = "tnum",
          .color = colorSpecFromRole(role),
          .maxLines = 1,
          .ellipsize = TextEllipsize::End,
      });
    }

    // "Firefox, Files".
    std::string appNames(const SettingsAgentsContext& ctx, const std::vector<std::string>& apps) {
      std::string out;
      for (const std::string& app : apps) {
        out += (out.empty() ? "" : ", ") + ctx.appName(app);
      }
      return out;
    }

    // The frame of a picture; the row's ground shows through until there is one.
    std::unique_ptr<Flex> frame(float width, float scale) {
      return ui::row({
          .align = FlexAlign::Center,
          .justify = FlexJustify::Center,
          .fill = colorSpecFromRole(ColorRole::Fill2),
          .radius = Style::scaledRadiusMd(scale),
          .clipChildren = true,
          .width = width * scale,
          .height = width * kPictureRatio * scale,
      });
    }

    // Holds the token that says whether its picture and label still stand.
    class LiveRow final : public Flex {
    public:
      [[nodiscard]] std::weak_ptr<const void> token() const { return m_token; }

    private:
      std::shared_ptr<const int> m_token = std::make_shared<int>(0);
    };

    AgentAtWork addFirst(Flex& card, const agents::Agent& agent, const SettingsAgentsContext& ctx) {
      const float scale = ctx.scale;
      AgentsModel* model = ctx.model;
      auto row = std::make_unique<LiveRow>();
      row->setDirection(FlexDirection::Horizontal);
      row->setAlign(FlexAlign::Center);
      row->setGap(Tokens::spaceP16 * scale);
      row->setFillWidth(true);
      row->setPadding(Tokens::spaceP12 * scale, 0.0F);

      auto screen = frame(kLiveWidth, scale);
      Label* nothing = nullptr;
      Image* image = nullptr;
      screen->addChild(
          ui::label({
              .out = &nothing,
              .text = i18n::tr("agents.card.no-picture"),
              .fontSize = Tokens::typeFootnote.size * scale,
              .color = colorSpecFromRole(ColorRole::Label2),
          })
      );
      screen->addChild(
          ui::image({
              .out = &image,
              .fit = ImageFit::Contain,
              .radius = Style::scaledRadiusMd(scale),
              .width = kLiveWidth * scale,
              .height = kLiveWidth * kPictureRatio * scale,
              .visible = false,
              .participatesInLayout = false,
          })
      );
      row->addChild(std::move(screen));

      auto side = ui::column({.align = FlexAlign::Start, .gap = Tokens::spaceP4 * scale, .flexGrow = 1.0F});
      side->addChild(line(agent.name, Tokens::typeHeadline.size * scale, ColorRole::Label1, FontWeight::SemiBold));
      const auto say = [appName = ctx.appName](const agents::Agent& now) {
        return agents::statusText(now, now.app.empty() ? std::string() : appName(now.app));
      };
      Label* status =
          static_cast<Label*>(side->addChild(line(say(agent), Tokens::typeFootnote.size * scale, ColorRole::Label2)));
      const bool works = agent.state == agents::State::Running;
      auto buttons = ui::row({.gap = Tokens::spaceP8 * scale});
      buttons->setPadding(Tokens::spaceP8 * scale, 0.0F, 0.0F, 0.0F);
      buttons->addChild(group::button(i18n::tr("agents.card.watch"), ButtonVariant::Default, scale, [model] {
        model->watch();
      }));
      buttons->addChild(
          group::button(agents::pauseText(agent.state), ButtonVariant::Default, scale, [model, id = agent.id, works] {
            model->pause(id, works);
          })
      );
      buttons->addChild(
          group::button(i18n::tr("agents.card.stop"), ButtonVariant::Destructive, scale, [model, id = agent.id] {
            model->stop(id);
          })
      );
      side->addChild(std::move(buttons));
      row->addChild(std::move(side));

      AgentAtWork live{
          .shown = row->token(),
          .update = [model, image, nothing, status, say, id = agent.id,
                     drawn = std::string()](Renderer& renderer) mutable {
            if (const agents::Agent* now = model->list().find(id); now != nullptr) {
              status->setText(say(*now));
            }
            if (const std::string& png = model->picture(); png != drawn) {
              drawn = png;
              const bool shown = !png.empty()
                  && image->setSourceBytes(renderer, reinterpret_cast<const std::uint8_t*>(png.data()), png.size());
              image->setVisible(shown);
              nothing->setVisible(!shown);
            }
          },
      };
      card.addChild(std::move(row));
      return live;
    }

    void addOther(Flex& card, const agents::Agent& agent, const SettingsAgentsContext& ctx) {
      AgentsModel* model = ctx.model;
      agents::Agent still = agent;
      still.since.reset(); // only the first one's time runs on
      Flex* row = page_rows::addTwoLineRow(
          card, "pointer-plus", agent.name,
          agents::statusText(still, agent.app.empty() ? std::string() : ctx.appName(agent.app)), ctx.scale
      );
      const bool works = agent.state == agents::State::Running;
      row->addChild(
          group::button(
              agents::pauseText(agent.state), ButtonVariant::Default, ctx.scale,
              [model, id = agent.id, works] { model->pause(id, works); }
          )
      );
      row->addChild(
          group::button(i18n::tr("agents.card.stop"), ButtonVariant::Destructive, ctx.scale, [model, id = agent.id] {
            model->stop(id);
          })
      );
    }

    AgentAtWork addWorking(Flex& content, const SettingsAgentsContext& ctx) {
      const auto active = ctx.model->list().active();
      if (active.empty()) {
        return {};
      }
      Flex& card = group::add(content, text("working"), ctx.scale);
      AgentAtWork live = addFirst(card, *active.front(), ctx);
      for (std::size_t i = 1; i < active.size(); ++i) {
        addOther(card, *active[i], ctx);
      }
      group::rule(card, ctx.scale);
      return live;
    }

    void addRules(Flex& content, const agents::Rules& rules, const SettingsAgentsContext& ctx) {
      const float scale = ctx.scale;
      AgentsModel* model = ctx.model;
      auto card = group::card(scale);
      card->addChild(
          group::row(
              text("may-ask"),
              ui::toggle(
                  {.checked = rules.mayAsk, .scale = scale, .onChange = [model](bool on) { model->setMayAsk(on); }}
              ),
              scale, text("may-ask-hint")
          )
      );
      card->addChild(
          group::row(
              text("locked"),
              ui::toggle(
                  {.checked = rules.stopWhenLocked,
                   .scale = scale,
                   .onChange = [model](bool on) { model->setStopWhenLocked(on); }}
              ),
              scale, text("locked-hint")
          )
      );
      auto keys = makeChordButton(ctx.stopChord, false, ColorRole::Label2, scale, ctx.openShortcuts);
      keys->setTabStop(true);
      keys->accessibleState().name = text("stop-all");
      card->addChild(group::row(text("stop-all"), std::move(keys), scale));
      group::rule(*card, scale);
      content.addChild(std::move(card));

      if (rules.programs.empty()) {
        return;
      }
      Flex& known = group::add(content, text("without-asking"), scale);
      for (const agents::Rules::Program& program : rules.programs) {
        Flex* row = page_rows::addTwoLineRow(
            known, "pointer-plus", program.name.empty() ? program.path : program.name, text("own-only"), scale
        );
        row->addChild(group::button(text("ask-again"), ButtonVariant::Default, scale, [model, path = program.path] {
          model->askAgain(path);
        }));
      }
      group::rule(known, scale);
    }

    // "Today 14:08 · 12 min".
    std::string whenText(const agents::Session& session, std::time_t now) {
      const std::time_t start = seconds(session.startedMs);
      const std::string began = when::day(start, now) + " " + when::clock(start);
      const std::string rest = session.live
          ? text("still-works")
          : formatShortDuration(
                std::chrono::seconds(std::max<std::int64_t>(60, (session.endedMs - session.startedMs) / 1000))
            );
      return began + " · " + rest;
    }

    std::string whereText(const agents::Session& session, const SettingsAgentsContext& ctx) {
      std::string where = session.scope ? agents::scopeText(*session.scope) : std::string();
      if (const std::string apps = appNames(ctx, session.apps); !apps.empty()) {
        where += (where.empty() ? "" : " · ") + apps;
      }
      return where;
    }

    void addHistory(Flex& content, const agents::History& history, const SettingsAgentsContext& ctx) {
      if (history.sessions.empty()) {
        if (history.failed) {
          content.addChild(pieces::note(text("history-failed"), ctx.scale, ColorRole::DangerText));
        }
        return;
      }
      auto deleteAll =
          group::button(text("delete-all"), ButtonVariant::Ghost, ctx.scale, [ask = ctx.confirmDelete] { ask({}); });
      auto palette = Button::defaultPalette(ButtonVariant::Ghost);
      for (auto* state : {&palette.normal, &palette.hover, &palette.pressed}) {
        state->label = colorSpecFromRole(ColorRole::AccentText);
      }
      static_cast<Button&>(*deleteAll).setCustomPalette(palette);
      Flex& card = group::add(content, text("history"), ctx.scale, std::move(deleteAll));
      const std::size_t shown =
          ctx.model->allShown() ? history.sessions.size() : std::min(kSessionsShown, history.sessions.size());
      for (std::size_t i = 0; i < shown; ++i) {
        const agents::Session& session = history.sessions[i];
        Flex* row = page_rows::addTwoLineRow(card, {}, session.name, whereText(session, ctx), ctx.scale);
        auto screen = frame(kRowPicture, ctx.scale);
        if (!session.picture.empty()) {
          screen->addChild(
              ctx.picture(session.picture, kRowPicture * ctx.scale, kRowPicture * kPictureRatio * ctx.scale)
          );
        }
        row->insertChildAt(0, std::move(screen));
        row->addChild(page_rows::valueText(whenText(session, ctx.now), ctx.scale));
        row->addChild(
            page_rows::chevronButton(
                session.name, ctx.scale,
                [open = ctx.openDetail, detail = agents_page::detailOf(session.name, session.id)] { open(detail); }
            )
        );
      }
      if (shown < history.sessions.size()) {
        (void)page_rows::addActionRow(card, text("show-all"), false, ctx.scale, [model = ctx.model] {
          model->showAll();
        });
      }
      group::rule(card, ctx.scale);
      page_rows::addFootnote(card, text(history.failed ? "history-failed" : "history-kept"), ctx.scale);
    }

    void addConnect(Flex& content, const SettingsAgentsContext& ctx) {
      Flex& card = group::add(content, text("connect"), ctx.scale);
      card.addChild(
          group::row(
              text("connect-any"),
              group::button(
                  text("copy"), ButtonVariant::Default, ctx.scale, [copy = ctx.copy] { copy(std::string(kCommand)); }
              ),
              ctx.scale, i18n::tr("settings.agents-page.connect-command", "command", std::string(kCommand))
          )
      );
    }

    std::string inputText(const agents::Step& step) {
      using Kind = agents::Step::Input::Kind;
      std::string out;
      for (std::size_t i = 0; i < step.inputs.size();) {
        const Kind kind = step.inputs[i].kind;
        std::size_t letters = 0;
        std::size_t times = 0;
        std::string keys;
        // Several of a kind in a row read as one.
        for (; i < step.inputs.size() && step.inputs[i].kind == kind; ++i) {
          const agents::Step::Input& input = step.inputs[i];
          times += input.times;
          letters += input.letters;
          keys += (keys.empty() ? "" : ", ") + input.keys + (input.times > 1 ? std::format(" ×{}", input.times) : "");
        }
        const long count = static_cast<long>(times);
        std::string part;
        switch (kind) {
        case Kind::Click:
          part = i18n::trp("settings.agents-page.clicked", count);
          break;
        case Kind::Move:
          part = text("moved");
          break;
        case Kind::Scroll:
          part = text("scrolled");
          break;
        case Kind::Drag:
          part = text("dragged");
          break;
        case Kind::Press:
          part = i18n::tr("settings.agents-page.pressed", "keys", keys);
          break;
        case Kind::Type:
          part = i18n::trp("settings.agents-page.typed", static_cast<long>(letters));
          break;
        }
        out += (out.empty() ? "" : " · ") + part;
      }
      return out;
    }

    std::string stepText(const agents::Step& step, const SettingsAgentsContext& ctx) {
      const std::string app = step.app.empty() ? text("a-window") : ctx.appName(step.app);
      const auto of = [&](std::string_view key) {
        return i18n::tr("settings.agents-page." + std::string(key), "app", app);
      };
      if (step.action == "window.look") {
        return of("looked");
      }
      if (step.action == "window.input") {
        return of("used");
      }
      if (step.action == "window.focus") {
        return of("focused");
      }
      if (step.action == "window.close") {
        return of("closed");
      }
      if (step.action == "window.move_to_workspace") {
        return of("moved-window");
      }
      if (step.action == "app.open") {
        return step.command.empty() ? text("opened-app")
                                    : i18n::tr("settings.agents-page.opened", "command", step.command);
      }
      if (step.action == "workspace.switch") {
        return text("switched");
      }
      if (step.action == "workspace.list") {
        return text("read-workspaces");
      }
      if (step.action == "output.list") {
        return text("read-screens");
      }
      return step.action;
    }

    std::unique_ptr<Node> stepPicture(const std::string& file, std::string caption, const SettingsAgentsContext& ctx) {
      const float scale = ctx.scale;
      auto out = ui::column({.align = FlexAlign::Start, .gap = Tokens::spaceP4 * scale});
      out->addChild(line(std::move(caption), Tokens::typeFootnote.size * scale, ColorRole::Label2));
      const float& kWidth = Tokens::componentAgentsSettingsPictureWidth;
      auto screen = frame(kWidth, scale);
      screen->addChild(ctx.picture(file, kWidth * scale, kWidth * kPictureRatio * scale));
      out->addChild(std::move(screen));
      return out;
    }

    void addSession(Flex& content, const agents::SessionSteps& opened, const SettingsAgentsContext& ctx) {
      const float scale = ctx.scale;
      AgentsModel* model = ctx.model;
      const agents::Session& session = opened.session;
      content.addChild(pieces::note(whenText(session, ctx.now) + " · " + whereText(session, ctx), scale));
      auto card = group::card(scale);
      const std::size_t shown = model->allShown() ? opened.steps.size() : std::min(kStepsShown, opened.steps.size());
      for (std::size_t i = 0; i < shown; ++i) {
        const agents::Step& step = opened.steps[i];
        std::string under = when::clock(seconds(step.atMs));
        for (const std::string& part : {step.title, inputText(step)}) {
          under += part.empty() ? "" : " · " + part;
        }
        const std::string title = stepText(step, ctx);
        auto* whole = static_cast<Flex*>(card->addChild(ui::column({.align = FlexAlign::Stretch, .fillWidth = true})));
        Flex* row = page_rows::addTwoLineRow(*whole, {}, title, std::move(under), scale);
        if (step.result != agents::Step::Result::Done) {
          row->addChild(
              page_rows::valueText(text(step.result == agents::Step::Result::Failed ? "failed" : "interrupted"), scale)
          );
        }
        if (step.before.empty() && step.after.empty()) {
          continue;
        }
        const bool open = model->openStep() == i;
        row->addChild(
            page_rows::chevronButton(
                title, scale, [model, i] { model->toggleStep(i); }, open ? "chevron-up" : "chevron-down"
            )
        );
        if (open) {
          auto pictures = ui::row({.wrap = true, .gap = Tokens::spaceP12 * scale, .fillWidth = true});
          pictures->setPadding(0.0F, 0.0F, Tokens::spaceP12 * scale, 0.0F);
          if (!step.before.empty()) {
            pictures->addChild(stepPicture(step.before, text(step.after.empty() ? "seen" : "before"), ctx));
          }
          if (!step.after.empty()) {
            pictures->addChild(stepPicture(step.after, text(step.before.empty() ? "seen" : "after"), ctx));
          }
          whole->addChild(std::move(pictures));
        }
      }
      if (shown < opened.steps.size()) {
        (void)page_rows::addActionRow(*card, text("show-all"), false, scale, [model] { model->showAll(); });
      }
      group::rule(*card, scale);
      content.addChild(std::move(card));
      if (shown == opened.steps.size() && !opened.steps.empty() && opened.steps.back().last) {
        content.addChild(pieces::note(text("no-more"), scale));
      }
      auto end = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::End, .fillWidth = true});
      end->addChild(
          group::button(text("delete-one"), ButtonVariant::Default, scale, [ask = ctx.confirmDelete, id = session.id] {
            ask(id);
          })
      );
      content.addChild(std::move(end));
    }

    std::optional<std::string_view> troubleKey(AgentsModel::Trouble trouble) {
      switch (trouble) {
      case AgentsModel::Trouble::None:
        return std::nullopt;
      case AgentsModel::Trouble::Unreachable:
        return "unreachable";
      case AgentsModel::Trouble::NotRead:
        return "not-read";
      case AgentsModel::Trouble::NotSaved:
        return "not-saved";
      case AgentsModel::Trouble::NotDeleted:
        return "not-deleted";
      }
      std::unreachable();
    }

  } // namespace

  namespace agents_page {

    bool owns(std::string_view detail) { return detail.starts_with(kDetail); }

    std::string detailOf(const std::string& name, const std::string& session) {
      return std::string(kDetail) + name + "\t" + session;
    }

    std::string sessionOf(std::string_view detail) {
      return owns(detail) ? std::string(detail.substr(detail.rfind('\t') + 1)) : std::string();
    }

  } // namespace agents_page

  AgentAtWork addSettingsAgents(Flex& content, const SettingsAgentsContext& ctx) {
    const AgentsModel& model = *ctx.model;
    if (const auto key = troubleKey(model.trouble())) {
      content.addChild(pieces::note(text(*key), ctx.scale, ColorRole::DangerText));
    }
    if (agents_page::owns(ctx.detail)) {
      if (model.opened()) {
        addSession(content, *model.opened(), ctx);
      } else if (model.openedGone()) {
        content.addChild(pieces::note(text("session-gone"), ctx.scale));
      }
      return {};
    }
    AgentAtWork live = addWorking(content, ctx);
    if (model.rules()) {
      addRules(content, *model.rules(), ctx);
    }
    if (model.history()) {
      addHistory(content, *model.history(), ctx);
    }
    addConnect(content, ctx);
    return live;
  }

} // namespace settings
