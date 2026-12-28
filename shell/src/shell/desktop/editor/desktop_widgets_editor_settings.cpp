#include "core/input/cursor_shape.h"
#include "i18n/i18n.h"
#include "render/core/render_styles.h"
#include "render/render_context.h"
#include "render/scene/input_area.h"
#include "shell/desktop/desktop_widget_settings_registry.h"
#include "shell/desktop/editor/desktop_widgets_editor.h"
#include "shell/desktop/widget_setting_rows.h"
#include "ui/builders.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "wayland/layer_surface.h"
#include "widgets/lockscreen_login_box.h"
#include "widgets/placed_widgets.h"
#include "widgets/setting_spec.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <linux/input-event-codes.h>
#include <optional>

namespace {

  constexpr float kInspectorWidth = 520.0F;
  constexpr float kInspectorCloseSize = 22.0F;
  constexpr float kSettingRowHeight = 34.0F;
  constexpr float kSettingLabelFlexGrow = 3.0F;
  constexpr float kSettingControlFlexGrow = 2.0F;

  using Settings = desktop_settings::WidgetSettings;

  bool settingChangeAffectsInspectorVisibility(std::string_view type, std::string_view changedKey) {
    return desktop_settings::settingRowsDependOn(desktop_settings::desktopWidgetSettingSpecs(type), changedKey)
        || desktop_settings::settingRowsDependOn(desktop_settings::commonDesktopWidgetSettingSpecs(type), changedKey);
  }

  desktop_settings::SettingRowContext rowContext(DesktopWidgetsEditor* editor) {
    return {
        .rowHeight = kSettingRowHeight,
        .labelGrow = kSettingLabelFlexGrow,
        .controlGrow = kSettingControlFlexGrow,
        .change = [editor](const std::string& key, WidgetSettingValue value) -> std::optional<double> {
          editor->applySettingChange(key, std::move(value));
          return std::nullopt;
        },
        .settle = {},
    };
  }

  void addSectionHeading(Flex& content, std::string_view labelKey, bool separator) {
    if (separator) {
      content.addChild(
          ui::separator({
              .orientation = SeparatorOrientation::HorizontalRule,
          })
      );
    }

    content.addChild(
        ui::label({
            .text = i18n::tr(labelKey),
            .fontSize = Style::fontSizeCaption,
            .fontWeight = static_cast<FontWeight>(Tokens::typeHeadline.weight),
            .color = colorSpecFromRole(ColorRole::AccentText),
        })
    );
  }

  std::unique_ptr<Flex> makeResetDefaultsRow(DesktopWidgetsEditor* editor, std::function<void()> onReset) {
    return ui::row(
        {
            .justify = FlexJustify::End,
            .paddingV = Style::spaceXs,
            .fillWidth = true,
        },
        ui::button({
            .text = i18n::tr("desktop-widgets.editor.settings.reset-defaults"),
            .variant = ButtonVariant::Ghost,
            .onClick = [editor, onReset = std::move(onReset)] {
              if (editor != nullptr) {
                onReset();
              }
            },
        })
    );
  }

  void addSettingsSection(
      Flex& content, const std::vector<settings::WidgetSettingSpec>& specs, const Settings& s,
      DesktopWidgetsEditor* editor, std::string_view labelKey, bool separator
  ) {
    if (!desktop_settings::anySettingRowShows(specs, s)) {
      return;
    }

    addSectionHeading(content, labelKey, separator);
    desktop_settings::addSettingRows(content, specs, s, rowContext(editor));
  }

  void addBackgroundSection(Flex& content, const Settings& s, DesktopWidgetsEditor* editor, std::string_view type) {
    const auto specs = desktop_settings::commonDesktopWidgetSettingSpecs(type);
    addSettingsSection(content, specs, s, editor, "desktop-widgets.editor.settings.background-section", true);
  }

} // namespace

void DesktopWidgetsEditor::applySettingChange(const std::string& key, WidgetSettingValue value) {
  deferEditorMutation([this, key, value = std::move(value)] {
    auto* state = findWidgetState(m_selectedWidgetId);
    if (state == nullptr) {
      return;
    }

    const bool collectionValue = std::holds_alternative<std::vector<std::string>>(value)
        || std::holds_alternative<WidgetSettingStringMap>(value);
    const bool rebuildInspector =
        settingChangeAffectsInspectorVisibility(state->type, key) || key == "background" || collectionValue;
    state->settings[key] = value;

    if (lockscreen_login_box::isLoginBoxWidget(*state)
        && (key == lockscreen_login_box::kLayoutKey
            || key == lockscreen_login_box::kShowSessionButtonsKey
            || key == lockscreen_login_box::kShowMediaKey
            || key == lockscreen_login_box::kShowWeatherKey)) {
      float screenWidth = 1920.0F;
      if (OverlaySurface* layoutSurface = findSurfaceForWidget(m_selectedWidgetId);
          layoutSurface != nullptr && layoutSurface->surface != nullptr) {
        screenWidth = static_cast<float>(layoutSurface->surface->width());
      }
      const lockscreen_login_box::LoginBoxStyle style = lockscreen_login_box::resolveStyle(state->settings);
      const bool showInfo = lockscreen_login_box::styleShowsInfoExtras(style);
      if (key == lockscreen_login_box::kLayoutKey) {
        lockscreen_login_box::defaultPanelSize(
            screenWidth, state->boxWidth, state->boxHeight, style.layout, style.showSessionButtons, showInfo
        );
      } else {
        state->boxHeight = lockscreen_login_box::defaultPanelHeight(style.layout, style.showSessionButtons, showInfo);
        lockscreen_login_box::clampPanelSize(
            screenWidth, state->boxWidth, state->boxHeight, style.layout, style.showSessionButtons, showInfo
        );
      }
    }

    OverlaySurface* surface = findSurfaceForWidget(m_selectedWidgetId);
    if (surface == nullptr) {
      return;
    }
    auto viewIt = surface->views.find(m_selectedWidgetId);
    if (viewIt == surface->views.end()) {
      return;
    }

    auto& view = viewIt->second;
    if (view.transformNode == nullptr) {
      return;
    }
    if (surface->surface == nullptr || m_renderContext == nullptr) {
      return;
    }
    m_renderContext->makeCurrent(surface->surface->renderTarget());
    Renderer& renderer = surface->surface->renderTarget().renderer();

    if (view.widget != nullptr && view.widget->applySetting(key, value, state->settings, renderer)) {
      applyViewState(view, *state, true);
      updateSelectionVisuals(*surface);
      if (rebuildInspector) {
        requestLayout();
      } else if (surface->surface != nullptr) {
        surface->surface->requestLayout();
        surface->surface->requestRedraw();
      }
      return;
    }

    auto newWidget = m_factory->create(state->type, state->settings, widgetContentScale());
    if (newWidget == nullptr) {
      return;
    }

    if (view.widget != nullptr) {
      const auto& children = view.transformNode->children();
      for (const auto& child : children) {
        view.transformNode->removeChild(child.get());
        break;
      }
    }

    newWidget->create();
    if (state->type == "audio_visualizer" || state->type == "fancy_audio_visualizer" || state->type == "button") {
      newWidget->setEditorPreview(true);
    }
    newWidget->setAnimationManager(&surface->animations);
    auto* surfacePtr = surface;
    newWidget->setUpdateCallback([surfacePtr] {
      if (surfacePtr->surface != nullptr) {
        surfacePtr->surface->requestUpdateOnly();
      }
    });
    newWidget->setLayoutCallback([surfacePtr] {
      if (surfacePtr->surface != nullptr) {
        surfacePtr->surface->requestUpdate();
      }
    });
    newWidget->setRedrawCallback([surfacePtr] {
      if (surfacePtr->surface != nullptr) {
        surfacePtr->surface->requestRedraw();
      }
    });
    newWidget->setFrameTickRequestCallback([surfacePtr] {
      if (surfacePtr->surface != nullptr) {
        surfacePtr->surface->requestFrameTick();
      }
    });
    newWidget->setBox(state->boxWidth, state->boxHeight);
    newWidget->update(renderer);
    newWidget->layout(renderer);

    view.intrinsicWidth = std::max(1.0F, newWidget->intrinsicWidth());
    view.intrinsicHeight = std::max(1.0F, newWidget->intrinsicHeight());
    auto widgetRoot = newWidget->releaseRoot();
    widgetRoot->setHitTestVisible(false);
    widgetRoot->setExcludeSubtreeFromTabOrder(true);
    view.transformNode->addChild(std::move(widgetRoot));
    view.widget = std::move(newWidget);

    applyViewState(view, *state, false);
    if ((state->type == "audio_visualizer" || state->type == "fancy_audio_visualizer") && surface->surface != nullptr) {
      surface->surface->requestFrameTick();
    }
    updateSelectionVisuals(*surface);
    if (rebuildInspector) {
      requestLayout();
    } else if (surface->surface != nullptr) {
      surface->surface->requestRedraw();
    }
  });
}

void DesktopWidgetsEditor::resetSelectedWidgetSettings() {
  deferEditorMutation([this] {
    auto* state = findWidgetState(m_selectedWidgetId);
    if (state == nullptr) {
      return;
    }

    desktop_settings::applyAllDesktopWidgetDefaultSettings(state->settings, state->type);
    if (lockscreen_login_box::isLoginBoxWidget(*state)) {
      lockscreen_login_box::normalizeSettings(state->settings);
      float screenWidth = 1920.0F;
      if (OverlaySurface* surface = findSurfaceForWidget(m_selectedWidgetId);
          surface != nullptr && surface->surface != nullptr) {
        screenWidth = static_cast<float>(surface->surface->width());
      }
      const lockscreen_login_box::LoginBoxStyle style = lockscreen_login_box::resolveStyle(state->settings);
      lockscreen_login_box::defaultPanelSize(
          screenWidth, state->boxWidth, state->boxHeight, style.layout, style.showSessionButtons,
          lockscreen_login_box::styleShowsInfoExtras(style)
      );
    }
    requestLayout();
  });
}

void DesktopWidgetsEditor::buildInspector(
    OverlaySurface& surface, Node& root, const DesktopWidgetState& selectedState
) {
  Renderer& renderer = surface.surface->renderTarget().renderer();
  auto handleArea = ui::inputArea({});
  handleArea->setParticipatesInLayout(false);
  handleArea->setZIndex(1);
  handleArea->setCursorShape(CursorShape::Move);
  handleArea->setOnPress([this, outputName = surface.outputName](const InputArea::PointerData& data) {
    if (data.button != BTN_LEFT) {
      return;
    }
    if (data.pressed) {
      startInspectorDrag(outputName);
    } else if (m_drag.mode == DragMode::InspectorMove && m_drag.surfaceOutputName == outputName) {
      finishDrag();
    }
  });
  handleArea->setOnMotion([this, outputName = surface.outputName](const InputArea::PointerData&) {
    if (m_drag.mode == DragMode::InspectorMove && m_drag.surfaceOutputName == outputName) {
      updateDrag();
    }
  });
  auto* handleAreaPtr = handleArea.get();

  auto scrollView = ui::scrollView({
      .width = kInspectorWidth,
      .height = 0.0F,
  });

  auto* content = scrollView->content();
  content->setDirection(FlexDirection::Vertical);
  content->setGap(Style::spaceXs);
  content->setPadding(Style::spaceSm, Style::spaceMd);

  const auto typeSpecs = desktop_settings::desktopWidgetSettingSpecs(selectedState.type);
  const auto backgroundSpecs = desktop_settings::commonDesktopWidgetSettingSpecs(selectedState.type);
  addSettingsSection(
      *content, typeSpecs, selectedState.settings, this, "desktop-widgets.editor.settings.widget-section", false
  );
  addBackgroundSection(*content, selectedState.settings, this, selectedState.type);
  if (desktop_settings::anySettingRowShows(typeSpecs, selectedState.settings)
      || desktop_settings::anySettingRowShows(backgroundSpecs, selectedState.settings)) {
    content->addChild(makeResetDefaultsRow(this, [this] { resetSelectedWidgetSettings(); }));
  }

  Flex* panelPtr = nullptr;
  Flex* handlePtr = nullptr;
  Flex* dragHandlePtr = nullptr;
  const float panelRadius = Style::scaledRadiusXl();
  auto panel = ui::column(
      {
          .out = &panelPtr,
          .align = FlexAlign::Stretch,
          .gap = 0.0F,
          .minWidth = kInspectorWidth,
          .maxWidth = kInspectorWidth,
          .clipChildren = true,
          .configure =
              [panelRadius](Flex& flex) {
                flex.setFill(colorSpecFromRole(ColorRole::SolidRegular, 0.94F));
                flex.setBorder(colorSpecFromRole(ColorRole::Stroke), Style::borderWidth);
                flex.setRadius(panelRadius);
                flex.setZIndex(201);
              },
      },
      ui::row(
          {
              .out = &handlePtr,
              .align = FlexAlign::Center,
              .gap = Style::spaceSm,
              .paddingV = Style::spaceXs,
              .paddingH = Style::spaceMd,
              .fill = colorSpecFromRole(ColorRole::Fill2, 0.85F),
              .minHeight = Style::controlHeight,
              .fillWidth = true,
              .width = kInspectorWidth,
              .configure = [panelRadius](Flex& flex) { flex.setRadii(Radii(panelRadius, panelRadius, 0.0F, 0.0F)); },
          },
          ui::row(
              {
                  .out = &dragHandlePtr,
                  .align = FlexAlign::Center,
                  .gap = Style::spaceXs,
                  .paddingV = Style::spaceXs,
                  .paddingH = Style::spaceSm,
                  .minHeight = Style::controlHeight,
              },
              ui::glyph({
                  .glyph = "menu-2",
                  .glyphSize = 14.0F,
              }),
              ui::label({
                  .text = desktop_settings::desktopWidgetTypeLabel(selectedState.type),
                  .fontSize = Style::fontSizeBody,
                  .fontWeight = static_cast<FontWeight>(Tokens::typeHeadline.weight),
              }),
              std::move(handleArea)
          ),
          ui::spacer(),
          ui::button({
              .glyph = "close",
              .name = i18n::tr("window-menu.close"),
              .glyphSize = 12.0F,
              .controlHeight = kInspectorCloseSize,
              .variant = ButtonVariant::Ghost,
              .minWidth = kInspectorCloseSize,
              .maxWidth = kInspectorCloseSize,
              .padding = 2.0F,
              .radius = Style::scaledRadiusSm(),
              .width = kInspectorCloseSize,
              .height = kInspectorCloseSize,
              .onClick =
                  [this] {
                    deferEditorMutation([this] {
                      m_inspectorOpen = false;
                      requestLayout();
                    });
                  },
          })
      ),
      std::move(scrollView)
  );

  surface.inspector = panelPtr;
  root.addChild(std::move(panel));
  panelPtr->layout(renderer);
  handleAreaPtr->setPosition(0.0F, 0.0F);
  handleAreaPtr->setFrameSize(dragHandlePtr->width(), dragHandlePtr->height());

  if (!surface.inspectorPositionInitialized && surface.toolbar != nullptr) {
    surface.inspectorX = surface.toolbarX;
    surface.inspectorY = surface.toolbarY + surface.toolbar->height() + Style::spaceSm;
    surface.inspectorPositionInitialized = true;
  }
  clampInspectorPosition(surface, panelPtr->width(), panelPtr->height());
  panelPtr->setPosition(surface.inspectorX, surface.inspectorY);
}
