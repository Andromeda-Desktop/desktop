#include "config/config_types.h"
#include "i18n/i18n.h"
#include "notification/notification_filter.h"
#include "notification/notification_settings.h"
#include "shell/settings/duration_choices.h"
#include "shell/settings/notification_apps.h"
#include "shell/settings/settings_choices.h"
#include "shell/settings/settings_content.h"
#include "shell/settings/settings_content_common.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_selection_style.h"
#include "app_catalog/desktop_entry.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/input.h"
#include "ui/controls/select.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "util/string_utils.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace settings {

  namespace {

    // Milliseconds a pop-up stays; no value = the sender's own time.
    constexpr std::array<double, 5> kTimesOnScreen{3000, 5000, 10000, 30000, 60000};

    std::string timeOnScreenLabel(std::int64_t ms) {
      if (ms == 0) {
        return i18n::tr("settings.options.duration.until-dismissed");
      }
      if (ms % 1000 == 0) {
        return durationLabel(ms / 1000);
      }
      return i18n::tr("time.units.second-plural", "count", std::format("{}", static_cast<double>(ms) / 1000.0));
    }

    void addTimeOnScreenRow(
        Flex& card, float scale, NotificationFilter& row, const std::function<void()>& persist
    ) {
      // A negative stored time means the sender's own, as no value does.
      const bool own = !row.overrideDuration.has_value() || *row.overrideDuration < 0;
      const std::vector<double> times =
          own ? std::vector<double>(kTimesOnScreen.begin(), kTimesOnScreen.end())
              : choiceValues(kTimesOnScreen, static_cast<double>(*row.overrideDuration));

      std::vector<std::string> labels{i18n::tr("settings.options.duration.default")};
      std::size_t selected = 0;
      for (std::size_t i = 0; i < times.size(); ++i) {
        const auto ms = static_cast<std::int64_t>(times[i]);
        labels.push_back(timeOnScreenLabel(ms));
        if (!own && ms == *row.overrideDuration) {
          selected = i + 1;
        }
      }

      auto line = page_rows::labelRow({}, i18n::tr("settings.notifications.filter.override-duration"), scale);
      line->addChild(
          ui::select({
              .options = std::move(labels),
              .selectedIndex = selected,
              .fontSize = Style::fontSizeBody * scale,
              .controlHeight = Style::controlHeight * scale,
              .glyphSize = Style::fontSizeBody * scale,
              .width = metrics::kSelectWidth * scale,
              .height = Style::controlHeight * scale,
              .onSelectionChanged = [&row, persist, times](std::size_t index, std::string_view /*label*/) {
                if (index == 0) {
                  row.overrideDuration = std::nullopt;
                } else if (index <= times.size()) {
                  row.overrideDuration = static_cast<std::int32_t>(times[index - 1]);
                }
                persist();
              },
          })
      );
      card.addChild(std::move(line));
    }

  } // namespace

  void buildNotificationFilterEntryDetailContent(
      Flex& parent, SettingsContentContext& ctx, NotificationFilter& row, const std::function<void()>& persist
  ) {
    const float scale = ctx.scale;
    // A rule about an installed app is named in the sheet's title; any other rule says what it matches.
    const bool editsSender = notification_apps::appOf(*desktopEntriesSnapshot(), row) == nullptr;
    const bool editsText = editsSender || !row.matchContent.empty();

    auto body = ui::column({.align = FlexAlign::Stretch, .gap = Style::spaceMd * scale});

    const auto addInput = [&](const std::string& caption, const std::string& value, const std::string& placeholder) {
      Input* input = nullptr;
      body->addChild(ui::column(
          {.align = FlexAlign::Stretch, .gap = Style::spaceXs * scale},
          makeLabel(caption, Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::Label2), FontWeight::Normal),
          ui::input({
              .out = &input,
              .value = value,
              .placeholder = placeholder,
              .fontSize = Style::fontSizeBody * scale,
              .controlHeight = Style::controlHeight * scale,
              .horizontalPadding = Style::spaceSm * scale,
          })
      ));
      return input;
    };
    Input* matchPtr = editsSender ? addInput(
                                        i18n::tr("settings.notifications.filter.match-label"), row.match,
                                        i18n::tr("settings.notifications.filter.match-placeholder")
                                    )
                                  : nullptr;
    Input* contentPtr = editsText ? addInput(
                                        i18n::tr("settings.notifications.filter.match-content-label"), row.matchContent,
                                        i18n::tr("settings.notifications.filter.match-content-placeholder")
                                    )
                                  : nullptr;

    // A rule that would match nothing keeps the sender it had.
    const auto flushInputs = [&row, matchPtr, contentPtr] {
      if (contentPtr != nullptr) {
        row.matchContent = StringUtils::trim(contentPtr->value());
        contentPtr->setValue(row.matchContent);
      }
      if (matchPtr != nullptr) {
        const std::string match = normalizeNotificationMatchToken(matchPtr->value());
        if (!match.empty() || !row.matchContent.empty()) {
          row.match = match;
          matchPtr->setValue(row.match);
        }
        matchPtr->setInvalid(match.empty() && row.matchContent.empty());
      }
    };
    const auto commitInputs = [flushInputs, persist] {
      flushInputs();
      persist();
    };
    for (Input* input : {matchPtr, contentPtr}) {
      if (input != nullptr) {
        input->setOnSubmit([commitInputs](const std::string& /*text*/) { commitInputs(); });
        input->setOnFocusLoss(commitInputs);
      }
    }
    const auto persistChoice = [flushInputs, persist] {
      flushInputs();
      persist();
    };

    Flex* card = page_rows::addCard(*body, scale);
    const auto addChoice = [&](const char* key, bool& value) {
      page_rows::addSwitchRow(*card, {}, i18n::tr(key), value, scale, [&value, persistChoice](bool on) {
        value = on;
        persistChoice();
      });
    };
    addChoice("settings.notifications.filter.show-toast", row.showToast);
    addChoice("settings.notifications.filter.save-history", row.saveHistory);
    addChoice("settings.notifications.filter.play-sound", row.playSound);
    addChoice("settings.notifications.filter.bypass-dnd", row.bypassDnd);
    addChoice("settings.notifications.filter.allow-permanent", row.allowPermanent);
    addTimeOnScreenRow(*card, scale, row, persistChoice);
    addSettingsRowSeparators(*card, scale);

    Flex* priorities = page_rows::addSection(
        *body, i18n::tr("settings.notifications.filter.allowed-urgencies-label"), nullptr, scale
    );
    for (const char* level : {"low", "normal", "critical"}) {
      const bool on = row.allowedUrgencies.empty() || std::ranges::contains(row.allowedUrgencies, level);
      auto line = page_rows::labelRow(
          {}, i18n::tr(std::string("settings.options.notification-urgency.") + level), scale
      );
      Toggle* toggle = nullptr;
      line->addChild(ui::toggle({.out = &toggle, .checked = on, .scale = scale}));
      toggle->setOnChange([&row, level, persistChoice, toggle](bool enabled) {
        std::vector<std::string> selected = row.allowedUrgencies.empty()
            ? std::vector<std::string>{"low", "normal", "critical"}
            : row.allowedUrgencies;
        if (!enabled && selected.size() <= 1) {
          // An empty list means every priority, so the last one stays on.
          toggle->setChecked(true);
          return;
        }
        std::erase(selected, std::string(level));
        if (enabled) {
          selected.emplace_back(level);
        }
        row.allowedUrgencies = normalizeFilterAllowedUrgencyStrings(selected);
        persistChoice();
      });
      priorities->addChild(std::move(line));
    }
    addSettingsRowSeparators(*priorities, scale);

    SettingsControlFactory::bindRowClicks(*body);
    parent.addChild(std::move(body));

    if (matchPtr == nullptr && contentPtr == nullptr) {
      return;
    }
    parent.addChild(ui::row(
        {.align = FlexAlign::Center, .gap = Style::spaceSm * scale, .fillWidth = true},
        ui::button({
            .text = i18n::tr("common.actions.apply"),
            .glyph = "check",
            .fontSize = Style::fontSizeBody * scale,
            .glyphSize = Style::fontSizeBody * scale,
            .variant = ButtonVariant::Default,
            .minHeight = Style::controlHeight * scale,
            .paddingV = Style::spaceSm * scale,
            .paddingH = Style::spaceMd * scale,
            .radius = Style::scaledRadiusMd(scale),
            .flexGrow = 1.0F,
            .onClick = [commitInputs, close = ctx.closeHostedEditor] {
              commitInputs();
              if (close) {
                close();
              }
            },
        })
    ));
  }

} // namespace settings
