#include "capture/screenshot_settings.h"

#include "capture/screenshot_settings_schema.h"
#include "config/config_types.h"

using namespace andromeda::config::schema;

const ScreenshotSettings& screenshotSettings(const Config& config) {
  return config.shell.features.get<ScreenshotSettings>();
}

const Schema<ScreenshotSettings>& screenshotSettingsSchema() {
  static const Schema<ScreenshotSettings> s = {
      field(
          &ScreenshotSettings::saveToFile, "save_to_file",
          RowSpec{
              .section = "screenshot",
              .group = "screenshot-output",
              .label = "shell.screenshot-save-to-file",
              .tags = "screenshot capture save file",
          }
      ),
      field(
          &ScreenshotSettings::copyToClipboard, "copy_to_clipboard",
          RowSpec{
              .section = "screenshot",
              .group = "screenshot-output",
              .label = "shell.screenshot-copy-to-clipboard",
              .tags = "screenshot capture clipboard copy",
          }
      ),
      retiredField<ScreenshotSettings>("freeze_screen"),
      field(
          &ScreenshotSettings::rememberLastRegion, "remember_last_region",
          RowSpec{
              .section = "screenshot",
              .group = "screenshot-capture",
              .label = "shell.screenshot-remember-last-region",
              .tags = "screenshot capture remember last region selection",
          }
      ),
      field(
          &ScreenshotSettings::showCursor, "show_cursor",
          RowSpec{
              .section = "screenshot",
              .group = "screenshot-capture",
              .label = "shell.screenshot-show-cursor",
              .tags = "screenshot capture show cursor pointer mouse",
          }
      ),
      enumField(
          &ScreenshotSettings::timer, "timer", kScreenshotTimers,
          RowSpec{
              .kind = RowSpec::Kind::Select,
              .section = "screenshot",
              .group = "screenshot-capture",
              .label = "shell.screenshot-timer",
              .tags = "screenshot capture timer delay countdown wait",
          }
      ),
      field(
          &ScreenshotSettings::annotate, "annotate",
          RowSpec{
              .section = "screenshot",
              .group = "screenshot-annotation",
              .label = "shell.screenshot-annotate",
              .tags = "screenshot annotate annotation draw edit markup",
          }
      ),
      field(
          &ScreenshotSettings::showPreview, "show_preview",
          RowSpec{
              .section = "screenshot",
              .group = "screenshot-annotation",
              .label = "shell.screenshot-show-preview",
              .tags = "screenshot preview card thumbnail drag pin after",
          }
      ),
      field(
          &ScreenshotSettings::pipeToCommand, "pipe_to_command",
          RowSpec{
              .section = "screenshot",
              .group = "screenshot-output",
              .label = "shell.screenshot-pipe-to-command",
              .tags = "screenshot capture run pipe command stdin",
          }
      ),
      field(
          &ScreenshotSettings::pipeCommand, "pipe_command",
          RowSpec{
              .kind = RowSpec::Kind::Text,
              .section = "screenshot",
              .group = "screenshot-output",
              .label = "shell.screenshot-pipe-command",
              .tags = "screenshot capture run pipe command stdin png",
              .placeholderKey = "settings.schema.shell.screenshot-pipe-command.placeholder",
              .width = 320.0F,
          }
      ),
      field(
          &ScreenshotSettings::directory, "directory",
          RowSpec{
              .kind = RowSpec::Kind::Text,
              .section = "screenshot",
              .group = "screenshot-output",
              .label = "shell.screenshot-directory",
              .tags = "screenshot capture directory folder save location",
              .placeholderKey = "settings.schema.shell.screenshot-directory.placeholder",
              .browse = RowSpec::Browse::Folder,
          }
      ),
      field(
          &ScreenshotSettings::filenamePattern, "filename_pattern",
          RowSpec{
              .kind = RowSpec::Kind::Text,
              .section = "screenshot",
              .group = "screenshot-output",
              .label = "shell.screenshot-filename-pattern",
              .tags = "screenshot capture filename pattern strftime",
              .placeholder = "screenshot_%Y%m%d_%H%M%S",
              .width = 280.0F,
          }
      ),
      field(
          &ScreenshotSettings::appendModeSuffix, "append_mode_suffix",
          RowSpec{
              .section = "screenshot",
              .group = "screenshot-output",
              .label = "shell.screenshot-append-mode-suffix",
              .tags = "screenshot filename suffix mode region window",
          }
      ),
      enumField(
          &ScreenshotSettings::format, "format", kScreenshotFormats,
          RowSpec{
              .kind = RowSpec::Kind::Select,
              .section = "screenshot",
              .group = "screenshot-output",
              .label = "shell.screenshot-format",
              .tags = "screenshot capture save file format png jpeg jpg webp jxl jpeg-xl",
          }
      ),
  };
  return s;
}

const andromeda::config::FeatureSettings& screenshotFeatureSettings() {
  static const andromeda::config::FeatureSettings feature = andromeda::config::declareSettings<ScreenshotSettings>(
      "shell", "screenshot", "mpris", screenshotSettingsSchema()
  );
  return feature;
}
