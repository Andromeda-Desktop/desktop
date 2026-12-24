#pragma once

#include "core/latest_request.h"
#include "shell/setup/setup_client.h"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <set>
#include <string>
#include <variant>

// The state of the import sheet, without any UI.
namespace setup {

  struct Reading {};
  struct Refused {
    Error error;
  };
  // The file changes nothing on this computer.
  struct Same {};
  // The row of the sheet a command is listed under: your own files have their own.
  [[nodiscard]] Part listOf(const Command& command);

  struct Ready {
    Plan plan;
    std::set<Part> parts;           // switched on by the user; see partOn
    std::set<std::string> commands; // Command::key() of those switched on
    Mode mode = Mode::Replace;
    bool refreshing = false; // the dry run for `mode` has not answered; `plan` is the previous one

    [[nodiscard]] std::size_t changes(Part part) const;
    [[nodiscard]] bool partOn(Part part) const;
    [[nodiscard]] bool canApply() const;
  };
  struct Applying {
    Ready ready;
  };
  struct Done {};
  // The apply failed; `ready` is kept to try again while the desktop is as it was (see Error::mayHaveChanged).
  struct Failed {
    Error error;
    Ready ready;
  };

  using SheetState = std::variant<Reading, Refused, Same, Ready, Applying, Done, Failed>;

  class ImportModel {
  public:
    [[nodiscard]] const SheetState& state() const noexcept { return m_state; }

    // Starts over for a file; the answer of its dry run carries the ticket.
    [[nodiscard]] LatestRequest::Ticket open();
    // The other mode needs a new dry run; nullopt when there is nothing to run.
    [[nodiscard]] std::optional<LatestRequest::Ticket> setMode(Mode mode);
    // False when the answer is late and changes nothing.
    bool previewed(LatestRequest::Ticket ticket, Result<Plan> plan);
    bool setPart(Part part, bool on);
    bool setCommand(const std::string& key, bool on);
    // From Ready, or again from Failed; nullopt when there is nothing to apply.
    [[nodiscard]] std::optional<ApplyRequest> apply(const std::filesystem::path& source);
    bool applied(Result<void> result);
    // The failure is put away without another try: Ready again.
    void dismissFailure();

  private:
    SheetState m_state = Reading{};
    LatestRequest m_preview;
  };

} // namespace setup
