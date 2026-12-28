// Text in pictures (docs/copy-text.md), under the screenshots of the Apps and tools page.
#include "capture/picture_text_settings.h"
#include "models/model_text.h"
#include "picture_text/picture_text_models.h"
#include "shell/settings/settings_content_common.h"
#include "shell/settings/settings_model_rows.h"
#include "shell/settings/settings_registry_internal.h"
#include "util/string_utils.h"

namespace settings::registry_detail {

  namespace {

    // The size or how far the download is stands before the button; why there is no model stands under the name.
    void addScript(RegistryContext& ctx, PictureTextModels& models, const picture_text::Model& model) {
      using i18n::tr;
      ButtonSetting button = modelButton(models, model);
      std::string problem;
      switch (model.state) {
      case ModelState::Included:
        button.value = tr("settings.picture-text.included");
        break;
      case ModelState::Absent:
        if (const auto failure = models.failures().find(model.name); failure != models.failures().end()) {
          problem = modelFailureText(failure->second, modelSizeText(model.size));
        } else {
          button.value = modelSizeText(model.size);
        }
        break;
      case ModelState::Loading:
        button.value = tr("settings.accessibility.downloading", "value", std::to_string(modelPercent(model)));
        break;
      case ModelState::Ready:
        button.value = modelSizeText(model.size);
        break;
      case ModelState::Broken:
        problem = tr("settings.accessibility.damaged");
        break;
      }
      ctx.entries.push_back(makeEntry(
          SettingsSection::TextInPictures, "picture-text-scripts", model.title, std::move(problem), {},
          std::move(button), "ocr script language download " + StringUtils::join(model.scripts, " ")
      ));
      ctx.entries.back().captionAlways = true;
    }

  } // namespace

  void add_picture_text_settings(RegistryContext& ctx) {
    using i18n::tr;
    using enum SettingsSection;
    PictureTextModels* models = ctx.env.pictureText;
    if (models == nullptr) {
      return;
    }
    const auto& cfg = pictureTextSettings(ctx.cfg);
    const auto openPage = ctx.env.openPage;

    if (openPage) {
      ctx.entries.push_back(makeEntry(
          Screenshot, "~text-in-pictures", tr("settings.pages.text-in-pictures"), {}, {},
          PageLinkSetting{
              .id = "screenshot.text_in_pictures_page",
              .value = {},
              .open = [openPage] { openPage("text-in-pictures", {}); },
          },
          "ocr copy text picture"
      ));
    }

    if (ctx.env.compositorSettings != nullptr && openPage) {
      ctx.entries.push_back(makeEntry(
          TextInPictures, "picture-text-copy", tr("settings.picture-text.screen-shortcut"), {}, {},
          KeysSetting{
              .shown = shortcutFor(*ctx.env.compositorSettings, "shell:copy-text"),
              .open = [openPage] { openPage("keyboard", {}); },
          },
          "ocr shortcut keys screen copy text"
      ));
    }
    const auto toggle = [&](const char* labelKey, const char* key, bool value) {
      ctx.entries.push_back(makeEntry(
          TextInPictures, "picture-text-copy", tr(labelKey), {}, {"shell", "picture_text", key}, ToggleSetting{value},
          "ocr copy text picture"
      ));
    };
    toggle("settings.picture-text.keep-line-breaks", "keep_line_breaks", cfg.keepLineBreaks);
    toggle("settings.picture-text.select-in-viewer", "select_in_viewer", cfg.selectInViewer);

    if (models->state() == PictureTextModels::State::Unavailable) {
      ctx.entries.push_back(makeEntry(
          TextInPictures, "picture-text-scripts", tr("settings.picture-text.unavailable"), {}, {},
          modelRetryButton(*models), "ocr script download"
      ));
      return;
    }
    for (const picture_text::Model& model : models->models()) {
      addScript(ctx, *models, model);
    }
  }

} // namespace settings::registry_detail
