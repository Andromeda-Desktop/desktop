#include "clipboard/clipboard_settings.h"

#include "config/config_types.h"
#include "config/enum_option.h"
#include "config/feature_settings.h"
#include "config/schema/ranges.h"

using namespace andromeda::config::schema;

namespace {

  constexpr EnumOption<ClipboardAutoPasteMode> kClipboardAutoPasteModes[] = {
      {ClipboardAutoPasteMode::Off, "off", "common.states.off"},
      {ClipboardAutoPasteMode::Auto, "auto", "common.states.auto"},
      {ClipboardAutoPasteMode::CtrlV, "ctrl_v", "settings.options.clipboard.auto-paste.ctrl-v"},
      {ClipboardAutoPasteMode::CtrlShiftV, "ctrl_shift_v", "settings.options.clipboard.auto-paste.ctrl-shift-v"},
      {ClipboardAutoPasteMode::ShiftInsert, "shift_insert", "settings.options.clipboard.auto-paste.shift-insert"},
  };

} // namespace

const ClipboardSettings& clipboardSettings(const Config& config) {
  return config.shell.features.get<ClipboardSettings>();
}

const andromeda::config::FeatureSettings& clipboardFeatureSettings() {
  static const Schema<ClipboardSettings> schema = {
      field(
          &ClipboardSettings::enabled, "clipboard_enabled",
          RowSpec{.section = "shell", .group = "clipboard", .tags = "clipboard history paste copy"}
      ),
      field(
          &ClipboardSettings::historyMaxEntries, "clipboard_history_max_entries", kClipboardHistoryMaxEntriesRange,
          RowSpec{
              .kind = RowSpec::Kind::Stepper,
              .section = "shell",
              .group = "clipboard",
              .tags = "clipboard history limit entries",
          }
      ),
      enumField(
          &ClipboardSettings::autoPaste, "clipboard_auto_paste", kClipboardAutoPasteModes,
          RowSpec{.kind = RowSpec::Kind::Select, .section = "shell", .group = "clipboard", .tags = "clipboard paste"}
      ),
      field(
          &ClipboardSettings::imageActionCommand, "clipboard_image_action_command",
          RowSpec{
              .kind = RowSpec::Kind::Text,
              .section = "shell",
              .group = "clipboard",
              .label = "shell.clipboard-image-action",
              .tags = "clipboard image action annotation editor external gimp satty gradia",
              .placeholderKey = "settings.schema.shell.clipboard-image-action.placeholder",
              .width = 320.0F,
          }
      ),
  };
  static const andromeda::config::FeatureSettings feature =
      andromeda::config::declareKeys<ClipboardSettings>("shell", "clipboard", schema);
  return feature;
}
