#include "shell/bar/widgets/workspaces_widget_definition.h"

namespace {

  settings::WidgetSettingVisibility labelsShown() {
    settings::WidgetSettingVisibility visibility;
    visibility.all = {{"show_labels", {"true"}}};
    return visibility;
  }

  // FocusHint labels the focused workspace only, so the occupied filter never bites there.
  settings::WidgetSettingVisibility occupiedFilterApplies() {
    settings::WidgetSettingVisibility visibility;
    visibility.all = {
        {"show_labels", {"true"}},
        {"style", {"regular", "minimal"}},
    };
    return visibility;
  }

  settings::WidgetSettingVisibility regularStyleOnly() {
    settings::WidgetSettingVisibility visibility;
    visibility.all = {{"style", {"regular"}}};
    return visibility;
  }

  settings::WidgetSettingVisibility focusHintStyleOnly() {
    settings::WidgetSettingVisibility visibility;
    visibility.all = {{"style", {"focus_hint"}}};
    return visibility;
  }

} // namespace

const noctalia::bar::WidgetDefinition<WorkspacesWidget::Options>& workspacesWidgetDefinition() {
  using noctalia::bar::field;
  using Options = WorkspacesWidget::Options;

  static const noctalia::bar::WidgetDefinition<Options> definition{
      .type = "workspaces",
      .fields = {
          field<&Options::hideWhenEmpty>({
              .key = "hide_when_empty",
          }),
          field<&Options::showAllOutputs>({
              .key = "show_all_outputs",
              .presentation =
                  settings::WidgetSettingPresentation{
                      .labelKey = "settings.widgets.settings.show-all-workspaces.label",
                  },
          }),
          field<&Options::showLabels>({
              .key = "show_labels",
          }),
          field<&Options::labelSource>({
              .key = "label_source",
              .choices =
                  {
                      {
                          .value = WorkspacesLabelSource::Id,
                          .configValue = "id",
                          .labelKey = "settings.widgets.options.id",
                      },
                      {
                          .value = WorkspacesLabelSource::Name,
                          .configValue = "name",
                          .labelKey = "settings.widgets.options.name",
                      },
                  },
              .presentation =
                  settings::WidgetSettingPresentation{
                      .segmented = true,
                      .visibleWhen = labelsShown(),
                  },
          }),
          field<&Options::labelsOnlyWhenOccupied>({
              .key = "labels_only_when_occupied",
              .presentation =
                  settings::WidgetSettingPresentation{
                      .visibleWhen = occupiedFilterApplies(),
                  },
          }),
          field<&Options::maxLabelChars>({
              .key = "max_label_chars",
              .minValue = 1.0,
              .maxValue = 20.0,
              .step = 1.0,
              .presentation =
                  settings::WidgetSettingPresentation{
                      .visibleWhen = labelsShown(),
                  },
          }),
          field<&Options::showIcons>({
              .key = "show_icons",
              .presentation =
                  settings::WidgetSettingPresentation{
                      .visibleWhen = focusHintStyleOnly(),
                  },
          }),
          field<&Options::style>({
              .key = "style",
              .choices =
                  {
                      {
                          .value = WorkspacesStyle::Regular,
                          .configValue = "regular",
                          .labelKey = "settings.widgets.options.regular",
                      },
                      {
                          .value = WorkspacesStyle::Minimal,
                          .configValue = "minimal",
                          .labelKey = "settings.widgets.options.minimal",
                      },
                      {
                          .value = WorkspacesStyle::FocusHint,
                          .configValue = "focus_hint",
                          .labelKey = "settings.widgets.options.focus-hint",
                      },
                  },
              .presentation =
                  settings::WidgetSettingPresentation{
                      .segmented = true,
                  },
          }),
          field<&Options::pillScale>({
              .key = "pill_scale",
              .minValue = 0.1,
              .maxValue = 1.0,
              .step = 0.05,
              .presentation =
                  settings::WidgetSettingPresentation{
                      .visibleWhen = regularStyleOnly(),
                  },
          }),
          field<&Options::activePillSize>({
              .key = "active_pill_size",
              .minValue = 0.25,
              .maxValue = 8.0,
              .step = 0.05,
              .presentation =
                  settings::WidgetSettingPresentation{
                      .visibleWhen = regularStyleOnly(),
                  },
          }),
          field<&Options::inactivePillSize>({
              .key = "inactive_pill_size",
              .minValue = 0.25,
              .maxValue = 8.0,
              .step = 0.05,
              .presentation =
                  settings::WidgetSettingPresentation{
                      .visibleWhen = regularStyleOnly(),
                  },
          }),
          field<&Options::focusedOutputOnly>({
              .key = "focused_output_only",
          }),
          field<&Options::changeColorOnHover>({
              .key = "change_color_on_hover",
          }),
          field<&Options::focusedColor>({
              .key = "focused_color",
          }),
          field<&Options::occupiedColor>({
              .key = "occupied_color",
          }),
          field<&Options::emptyColor>({
              .key = "empty_color",
          }),
          field<&Options::urgentColor>({
              .key = "urgent_color",
          }),
      },
  };
  return definition;
}
