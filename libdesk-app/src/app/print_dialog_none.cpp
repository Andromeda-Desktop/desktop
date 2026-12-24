#include "app/print_dialog.h"

namespace desk {

  struct PrintDialog::Impl {};

  PrintDialog::PrintDialog(SessionBus* /*bus*/) {}

  PrintDialog::~PrintDialog() = default;

  bool PrintDialog::supported() { return false; }

  void PrintDialog::print(const std::string& /*parentWindow*/, const std::string& /*title*/, int /*document*/,
                          std::function<void()> failed) {
    failed();
  }

} // namespace desk
