#pragma once

#include <functional>
#include <memory>
#include <string>

class SessionBus;

namespace desk {

  // Opens the system print dialog with a finished PDF: the Print portal on Linux (print_dialog.cpp). There is none on
  // macOS yet (print_dialog_none.cpp).
  class PrintDialog {
  public:
    explicit PrintDialog(SessionBus* bus);
    ~PrintDialog();
    PrintDialog(const PrintDialog&) = delete;
    PrintDialog& operator=(const PrintDialog&) = delete;

    [[nodiscard]] static bool supported();

    // Hands over `document`, an fd open for reading; the caller keeps and closes its own copy. The dialog reads it on
    // its own from there, with the choices, the job and its messages. `failed` runs on the loop thread when no dialog
    // came. parentWindow: AppWindow::exportHandle()'s handle or "".
    void print(const std::string& parentWindow, const std::string& title, int document, std::function<void()> failed);

  private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
  };

} // namespace desk
