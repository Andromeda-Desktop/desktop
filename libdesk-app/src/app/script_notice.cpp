#include "app/script_notice.h"

#include "i18n/i18n.h"
#include "ui/files/file_format.h"

#include <algorithm>
#include <utility>

namespace script_notice {

  namespace {
    void download(
        picture_text::Client& client, const std::string& name, const std::string& title,
        const std::weak_ptr<const void>& alive, const Show& show
    ) {
      client.download(name, [title, alive, show](std::optional<picture_text::Error> error) {
        if (!alive.expired()) {
          show(i18n::tr(error ? "desk.text.download-failed" : "desk.text.downloading", "script", title), {}, {});
        }
      });
    }
  } // namespace

  void offer(
      picture_text::Client& client, std::string name, Words words, std::string otherwise,
      std::weak_ptr<const void> alive, Show show
  ) {
    client.models([&client, name = std::move(name), words = std::move(words), otherwise = std::move(otherwise),
                   alive = std::move(alive),
                   show = std::move(show)](std::expected<std::vector<picture_text::Model>, picture_text::Error> models) {
      if (alive.expired()) {
        return;
      }
      if (models) {
        const auto model = std::ranges::find(*models, name, &picture_text::Model::name);
        if (model != models->end()) {
          switch (model->state) {
          case ModelState::Loading:
            show(i18n::tr("desk.text.downloading", "script", model->title), {}, {});
            return;
          case ModelState::Absent:
          case ModelState::Broken: {
            const std::string size = formatFileSize(model->size);
            show(
                words ? words(model->title, size)
                      : i18n::tr("desk.text.script-missing", "script", model->title, "size", size),
                i18n::tr("desk.text.download"),
                [&client, name, title = model->title, alive, show] { download(client, name, title, alive, show); }
            );
            return;
          }
          case ModelState::Included:
          case ModelState::Ready:
            break;
          }
        }
      }
      if (!otherwise.empty()) {
        show(otherwise, {}, {});
      }
    });
  }

} // namespace script_notice
