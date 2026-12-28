#include "ui/dialogs/file_dialog_popup.h"

#include "render/render_context.h"
#include "render/scene/input_dispatcher.h"
#include "render/scene/node.h"
#include "platform/input_events.h"
#include "ui/controls/box.h"

#include <utility>

FileDialogPopup::~FileDialogPopup() { destroyPopup(); }

void FileDialogPopup::initialize(
    Display& display, const UiSettings& settings, RenderContext& renderContext, LayerPopupHostRegistry& popupHosts,
    ThumbnailService& thumbnails
) {
  initializeBase(display, settings, renderContext, popupHosts);
  m_thumbnails = &thumbnails;
}

bool FileDialogPopup::openFileDialog() {
  if (m_thumbnails == nullptr) {
    return false;
  }

  // FileDialogSheet is constructed before openPopup so we can query its
  // preferred size and so that buildScene -> populateContent has a live
  // m_dialog to plug into the scene.
  auto dialog = std::make_unique<FileDialogSheet>(m_thumbnails);
  dialog->setHost(this);
  dialog->setContentScale(uiScale());

  const auto width = static_cast<std::uint32_t>(dialog->preferredWidth());
  const auto height = static_cast<std::uint32_t>(dialog->preferredHeight());

  m_dialog = std::move(dialog);
  if (!openPopup(width, height)) {
    m_dialog.reset();
    return false;
  }
  return true;
}

void FileDialogPopup::closeFileDialogWithoutResult() { destroyPopup(); }

void FileDialogPopup::populateContent(Node* contentParent, std::uint32_t /*width*/, std::uint32_t /*height*/) {
  if (m_dialog == nullptr) {
    return;
  }
  // No padding here: the sheet's own fills reach the card's corners.
  m_dialog->setCardRadius(m_bgNode->style().radius.tl);
  m_dialog->setAnimationManager(&animations());
  m_dialog->create();
  m_dialog->onOpen({});
  if (m_dialog->root() != nullptr) {
    contentParent->addChild(m_dialog->releaseRoot());
  }
}

void FileDialogPopup::layoutSheet(float contentWidth, float contentHeight) {
  if (m_dialog == nullptr) {
    return;
  }
  m_dialog->layout(renderer(), contentWidth, contentHeight);
}

void FileDialogPopup::cancelToFacade() { FileDialog::cancelIfPending(); }

InputArea* FileDialogPopup::initialFocusArea() { return m_dialog != nullptr ? m_dialog->initialFocusArea() : nullptr; }

float FileDialogPopup::computePadding(float /*scale*/) const {
  // The sheet draws its own sidebar to the edge.
  return 0.0F;
}

void FileDialogPopup::runUpdatePhase() {
  if (m_dialog != nullptr) {
    m_dialog->update(renderer());
  }
}

bool FileDialogPopup::preDispatchKeyboard(const KeyboardEvent& event) {
  if (m_dialog == nullptr) {
    return false;
  }
  return m_dialog->handleKey(event);
}

void FileDialogPopup::onSheetClose() {
  if (m_dialog != nullptr) {
    m_dialog->onClose();
    m_dialog.reset();
  }
}

void FileDialogPopup::focusArea(InputArea* area) { inputDispatcher().setFocus(area); }

InputArea* FileDialogPopup::focusedArea() const {
  // const_cast is safe: focusedArea() is logically const (read-only) on the
  // dispatcher; the dispatcher's accessor is non-const-correct but the
  // returned pointer is what we want to expose.
  return const_cast<FileDialogPopup*>(this)->inputDispatcher().focusedArea();
}

void FileDialogPopup::accept(std::optional<std::filesystem::path> result) {
  closeAfterAccept(FileDialog::settle(std::move(result)));
}
