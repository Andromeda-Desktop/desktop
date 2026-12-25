// Copy Text for pictures (docs/copy-text.md): the job over the selection and its notices.
#include "files_window.h"

#include "core/files/directory_scanner.h"
#include "core/text_clipboard.h"
#include "files_app.h"
#include "i18n/i18n.h"
#include "image_loader.h"
#include "ui/controls/input.h"
#include "ui/files/file_format.h"

#include <algorithm>

namespace {
  // A picture for the text reader: at most picture_text::kMaxPixels.
  constexpr std::uint32_t kTextBox = 8000;
} // namespace

bool FilesWindow::canCopyText() const {
  if (isPicker() || inTrash() || adminHere() != nullptr || !hasSelection()) {
    return false;
  }
  return std::ranges::all_of(selectedPaths(), [](const std::filesystem::path& path) {
    return DirectoryScanner::isImagePath(path);
  });
}

void FilesWindow::copyText() {
  picture_text::Client* client = m_app.pictureText();
  if (client == nullptr || !canCopyText()) {
    return;
  }
  cancelCopyText();
  if (!m_textDecoder) {
    m_textDecoder = std::make_unique<preview::ImageDecoder>();
  }
  m_copyText = std::make_unique<CopyTextJob>(
      *client, selectedPaths(),
      CopyTextJob::Hooks{
          .decode =
              [this](const std::filesystem::path& path, std::function<void(std::optional<CopyTextJob::Raster>)> done) {
                m_textDecoder->request(path.string(), kTextBox, kTextBox, [done = std::move(done)](preview::Pixels px) {
                  if (px.width == 0) {
                    done(std::nullopt);
                    return;
                  }
                  done(CopyTextJob::Raster{
                      .picture = {.pixels = px.bytes, .width = px.width, .height = px.height, .stride = px.stride,
                                  .format = picture_text::PixelFormat::Rgba},
                      .owner = px.owner});
                });
              },
          .keepLineBreaks = [this] { return m_app.pictureTextSettings().keepLineBreaks; },
          .progress =
              [this](std::size_t index, std::size_t count) {
                m_copyTextAt = index;
                m_copyTextCount = count;
                showCopyTextProgress();
              },
          .done = [this](CopyTextJob::Result result) { finishCopyText(std::move(result)); },
      }
  );
  m_copyText->start();
}

void FilesWindow::cancelCopyText() {
  if (!m_copyText) {
    return;
  }
  m_copyText.reset();
  m_textDecoder->cancel();
  m_toast.hide();
  syncToast();
}

// Stays until the job ends, so it can be cancelled.
void FilesWindow::showCopyTextProgress() {
  std::string text = m_copyTextCount == 1
      ? i18n::tr("files.toast.text-reading")
      : i18n::tr("files.toast.text-reading-many", "n", m_copyTextAt + 1, "count", m_copyTextCount);
  m_toastTimer.stop();
  m_toast.show(std::move(text), i18n::tr("common.actions.cancel"), [this] { cancelCopyText(); });
  syncToast();
}

void FilesWindow::finishCopyText(CopyTextJob::Result result) {
  m_copyText.reset(); // its last call: it touches nothing after it
  using Kind = CopyTextJob::Result::Kind;
  switch (result.kind) {
  case Kind::Failed:
    showToast(i18n::tr("files.toast.text-failed", "name", result.unread.filename().string()), false, {});
    return;
  case Kind::Text:
    if (TextClipboard* clipboard = Input::textClipboard()) {
      clipboard->setClipboardText(result.text);
    }
    break;
  case Kind::Nothing:
    break;
  }
  const bool copied = result.kind == Kind::Text;
  std::string plain = i18n::tr(copied ? "files.toast.text-copied" : "files.toast.text-none");
  if (result.missing.empty()) {
    showToast(std::move(plain), false, {});
  } else {
    m_toast.hide(); // the progress goes; the notice waits for the model's name and size
    syncToast();
    offerTextModel(result.missing.front(), copied, std::move(plain));
  }
}

// A script that is not on this computer: its name, size and Download.
void FilesWindow::offerTextModel(const std::string& name, bool copied, std::string otherwise) {
  m_app.pictureText()->models(
      [this, name, copied, otherwise = std::move(otherwise), alive = std::weak_ptr<bool>(m_alive)](
          std::expected<std::vector<picture_text::Model>, picture_text::Error> models
      ) {
        if (alive.expired() || m_copyText) {
          return;
        }
        const picture_text::Model* model = nullptr;
        if (models) {
          const auto found = std::ranges::find(*models, name, &picture_text::Model::name);
          model = found != models->end() && found->state == "absent" ? &*found : nullptr;
        }
        if (model == nullptr) {
          showToast(otherwise, false, {});
          return;
        }
        showToast(
            i18n::tr(
                copied ? "files.toast.text-copied-without" : "files.toast.text-script-missing", "script", model->title,
                "size", formatFileSize(model->size)
            ),
            false, [this, name, title = model->title] { downloadTextModel(name, title); },
            i18n::tr("files.toast.text-download")
        );
      }
  );
}

void FilesWindow::downloadTextModel(const std::string& name, const std::string& title) {
  m_app.pictureText()->download(
      name, [this, title, alive = std::weak_ptr<bool>(m_alive)](std::optional<picture_text::Error> error) {
        if (!alive.expired()) {
          showToast(
              i18n::tr(error ? "files.toast.text-download-failed" : "files.toast.text-downloading", "script", title),
              false, {}
          );
        }
      }
  );
}
