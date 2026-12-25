// Copy Text for pictures (docs/copy-text.md): the job over the selection and its notices.
#include "files_window.h"

#include "app/script_notice.h"
#include "core/files/directory_scanner.h"
#include "core/text_clipboard.h"
#include "files_app.h"
#include "i18n/i18n.h"
#include "image_loader.h"
#include "ui/controls/input.h"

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
    showToast(
        result.unread == 1 ? i18n::tr("files.toast.text-failed", "name", result.firstUnread.filename().string())
                           : i18n::tr("files.toast.text-failed-all", "count", result.unread),
        false, {}
    );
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
  const std::size_t unread = result.unread;
  std::string plain =
      unread == 0 ? i18n::tr(copied ? "files.toast.text-copied" : "files.toast.text-none")
                  : i18n::trp(copied ? "files.toast.text-copied-unread" : "files.toast.text-none-unread",
                              static_cast<long>(unread));
  if (result.missing.empty()) {
    showToast(std::move(plain), false, {});
  } else {
    m_toast.hide(); // the progress goes; the notice waits for the model's name and size
    syncToast();
    script_notice::Words words;
    if (unread != 0) {
      words = [plain](const std::string& script, const std::string& size) {
        return i18n::tr("files.toast.text-and-script", "notice", plain, "script", script, "size", size);
      };
    } else if (copied) {
      words = [](const std::string& script, const std::string& size) {
        return i18n::tr("files.toast.text-copied-without", "script", script, "size", size);
      };
    }
    script_notice::offer(
        *m_app.pictureText(), result.missing.front(), std::move(words), std::move(plain), m_alive,
        [this](std::string text, std::string actionLabel, std::function<void()> action) {
          if (!m_copyText) { // a newer job has the notice
            showToast(std::move(text), false, std::move(action), std::move(actionLabel));
          }
        }
    );
  }
}
