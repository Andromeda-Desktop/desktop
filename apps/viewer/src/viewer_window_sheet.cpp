#include "viewer_window.h"

#include "app/app_window.h"
#include "core/log.h"

// An Excel file in the window.
namespace viewer {

  namespace {
    constexpr Logger kLog("viewer");
  }

  void ViewerWindow::enterSheet() {
    const bool again = m_lost && m_sheetView != nullptr;
    if (!again) {
      m_sheetView = std::make_unique<SheetView>(SheetView::Host{
          .window = &m_window, .helper = [this] { return m_helper.get(); },
          .change =
              [this](std::string body, std::function<void(bool)> done) {
                const auto both = std::make_shared<std::function<void(bool)>>(std::move(done));
                change({.msg = {.op = preview::op::SheetChange}, .body = {body.begin(), body.end()}}, [both](std::uint32_t) { (*both)(true); },
                       [both](std::uint32_t) { (*both)(false); });
              },
          .history = [this](bool forth) { forth ? redo() : undo(); },
          .say =
              [this](const std::string& words) {
                if (m_toast) {
                  m_toast(words, {}, {});
                }
              },
          .changed = [] {}, .follow = [](const std::string&) {}, .paper = [] { return 0xFFFFFFU; }});
    }
    m_mode = Mode::Sheet;
    kLog.info("opened a workbook");
    if (m_lost) {
      repaired();
    } else {
      m_sheetView->start();
    }
    rebuild();
    if (m_opened) {
      m_opened();
    }
    if (!again) {
      lookForUnsaved();
    }
    checkFile(); // what was written while it opened
  }

} // namespace viewer
