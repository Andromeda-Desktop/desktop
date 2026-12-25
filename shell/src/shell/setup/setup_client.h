#pragma once

#include "core/latest_request.h"
#include "core/process/process.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

// The only place that runs andromeda-setup and reads its JSON.
namespace setup {

  // The parts of a setup file, in the order the sheets list them.
  enum class Part : std::uint8_t { Look, Desktop, Input, App, Apps, Files, Machine, System, Command };
  [[nodiscard]] std::string_view partId(Part part);
  [[nodiscard]] std::optional<Part> partFromId(std::string_view id);

  enum class Mode : std::uint8_t { Replace, Add };

  // The helper's own {code, message, hint}; a helper that cannot be asked gives the same with a code of ours:
  // "missing", "timeout", "bad-reply", "busy".
  struct Error {
    std::string code;
    std::string message;
    std::string hint;
    bool operator==(const Error&) const = default;
    // No answer came, or the helper could not put the old settings back. After any other error nothing has changed.
    [[nodiscard]] bool mayHaveChanged() const {
      return code == "timeout" || code == "bad-reply" || code == "unfinished";
    }
  };

  template <typename T> using Result = std::expected<T, Error>;

  enum class State : std::uint8_t { Switched, Kept };

  struct Entry {
    std::int64_t number = 0;
    std::string name;
    std::int64_t applied = 0; // seconds since the epoch
    State state = State::Kept;
    bool current = false;
    std::optional<std::int64_t> deadline; // only a timed setup
    std::optional<std::int64_t> restored; // a restore: when the setup it went back to was applied
    std::vector<std::string> because;     // why it is timed: "display", "input", "machine", "scale"
    bool pending = false;                 // it has steps that are not over
  };

  // What an import does outside the settings files, one step of each kind at most, in the order they run.
  enum class StepId : std::uint8_t { Language, Timezone, Packages, Flatpak, ByHand };
  [[nodiscard]] std::string_view stepName(StepId id);
  enum class StepPhase : std::uint8_t { Waiting, Running, Done, Failed, Skipped };
  [[nodiscard]] std::string_view phaseName(StepPhase phase);

  struct Step {
    StepId id = StepId::Language;
    StepPhase phase = StepPhase::Waiting;
    std::string old; // language and time zone; empty: nothing was set
    std::string now;
    std::vector<std::string> names; // packages, Flatpak apps and those to install by hand
    std::string message;            // why a failed one failed
    [[nodiscard]] bool open() const {
      return phase == StepPhase::Waiting || phase == StepPhase::Running || phase == StepPhase::Failed;
    }
    bool operator==(const Step&) const = default;
  };

  struct StepList {
    std::int64_t number = 0;
    std::vector<Step> steps;
    bool operator==(const StepList&) const = default;
  };

  // What a restore answers beside doing it.
  struct Restored {
    std::optional<std::int64_t> number; // empty: nothing to change
    std::vector<std::string> stays;     // apps installed since, which stay
    std::size_t skipped = 0;            // steps that no longer run
  };

  // An app a setup lists, and whether this computer lacks it.
  struct AppName {
    std::string name;
    bool missing = false;
  };

  struct Apps {
    std::vector<AppName> repo;
    std::vector<AppName> tools;
    std::vector<AppName> aur;
    std::vector<AppName> flatpak;
  };

  // One of the files an entry of your own files writes.
  struct OwnFile {
    std::string path; // "~/…"
    std::uint64_t bytes = 0;
    bool replaced = false;
  };

  struct OwnBrings {
    bool folder = false;
    std::vector<OwnFile> files;
  };

  // A line of the list of your own files.
  struct OwnEntry {
    std::string path; // "~/…"
    bool folder = false;
    std::size_t files = 0;
    std::uint64_t bytes = 0;
    bool missing = false; // nothing stands at the path now
  };

  struct Path {
    std::string owner;
    std::string path;
  };

  struct LeftOut {
    std::string owner;
    std::string path;
    std::string reason;
  };

  struct Command {
    std::string owner;
    std::string path;
    std::string text;
    bool taken = false;
    std::optional<OwnBrings> own; // set: an entry of your own files
    // As `apply --command` names it.
    [[nodiscard]] std::string key() const { return owner + ':' + path; }
  };

  struct ExportPart {
    std::size_t settings = 0;
    std::size_t files = 0;
    std::vector<Path> paths;
  };

  struct ExportPreview {
    std::map<Part, ExportPart> parts;
    std::vector<LeftOut> leftOut;
    std::vector<Command> commands;
    std::size_t images = 0;
    std::uint64_t bytes = 0;
  };

  struct OwnList {
    std::vector<OwnEntry> entries;
    std::vector<LeftOut> leftOut;
    std::uint64_t bytes = 0; // what all of them hold
    std::uint64_t limit = 0; // the most a setup carries
  };

  struct Change {
    Part part = Part::Look;
    std::string owner;
    std::string path;
    nlohmann::json old; // null: no value of its own
    nlohmann::json now;
  };

  struct PartPlan {
    std::size_t changes = 0;
    std::size_t defaults = 0;
  };

  struct Plan {
    std::string name;
    std::optional<std::int64_t> created;
    std::string andromeda;
    std::map<Part, PartPlan> parts; // every part the file has
    std::vector<Change> changes;
    std::vector<Command> commands;
    std::vector<LeftOut> leftOut;
    std::vector<Path> notApplied;
    std::map<std::string, std::string> pictures; // "shell:wallpaper.default" -> file name
    std::optional<Apps> apps;                    // only of a file with the apps part
  };

  // What `folder status` asks the shell to watch.
  struct WatchList {
    std::set<std::filesystem::path> files;
    std::set<std::filesystem::path> folders;
    bool operator==(const WatchList&) const = default;
  };

  struct FolderStatus {
    std::optional<std::filesystem::path> path; // absent: no folder is kept
    std::set<Part> parts;
    std::vector<std::string> outside; // the names something else changed
    std::optional<Error> error;       // why the changed folder cannot be read
    WatchList watch;
    bool operator==(const FolderStatus&) const = default;
  };

  // What `folder write` did.
  enum class Wrote : std::uint8_t { Written, Same, Off, Waiting, Outside };

  [[nodiscard]] Result<FolderStatus> parseFolderStatus(const process::RunResult& run);
  [[nodiscard]] Result<Wrote> parseFolderWrite(const process::RunResult& run);
  // True: the folder holds a setup already, and nothing was written there.
  [[nodiscard]] Result<bool> parseFolderSet(const process::RunResult& run);
  [[nodiscard]] Result<std::vector<Entry>> parseList(const process::RunResult& run);
  [[nodiscard]] Result<ExportPreview> parseExportPreview(const process::RunResult& run);
  [[nodiscard]] Result<Plan> parsePlan(const process::RunResult& run);
  [[nodiscard]] Result<OwnList> parseOwnList(const process::RunResult& run);
  [[nodiscard]] Result<StepList> parseSteps(const process::RunResult& run);
  [[nodiscard]] Result<Restored> parseRestore(const process::RunResult& run);
  // For the calls of which only success matters.
  [[nodiscard]] Result<void> parseDone(const process::RunResult& run);

  struct ApplyRequest {
    std::filesystem::path source;
    std::vector<Part> parts;
    std::vector<std::string> commands; // Command::key()
    Mode mode = Mode::Replace;
  };

  class Client {
  public:
    // /usr/lib/andromeda/andromeda-setup; a debug build takes ANDROMEDA_SETUP_HELPER instead.
    [[nodiscard]] static std::string defaultHelper();

    explicit Client(std::string helper = defaultHelper());
    ~Client();
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;

    template <typename T> using Done = std::function<void(Result<T>)>;

    // A newer call of the same kind cancels the older one, whose answer never arrives.
    void list(Done<std::vector<Entry>> done);
    void previewExport(const std::set<Part>& parts, Done<ExportPreview> done);
    // `pictures` must exist and be empty.
    void previewApply(
        const std::filesystem::path& source, Mode mode, const std::filesystem::path& pictures, Done<Plan> done
    );
    void ownFiles(Done<OwnList> done);
    // What an export of your own files alone would leave out.
    void previewOwnFiles(Done<ExportPreview> done);
    // Forgets the previews and the list of your own files: they are cancelled and never answer.
    void cancelPreviews();
    void cancelExportPreview();

    // These change something: while one of a kind runs, another one answers "busy".
    void writeExport(
        const std::filesystem::path& target, const std::string& name, const std::set<Part>& parts, bool overwrite,
        Done<void> done
    );
    void apply(const ApplyRequest& request, Done<void> done);
    // Answers with the steps that now wait to run.
    void keep(Done<StepList> done);
    void undo(Done<void> done);
    void restore(std::int64_t number, Done<Restored> done);
    // Every step of setup `number`; setup::Steps is the one caller of this and of step().
    void steps(std::int64_t number, Done<StepList> done);
    void step(std::int64_t number, StepId id, StepPhase phase, const std::string& message, Done<StepList> done);
    void addOwnFiles(const std::filesystem::path& path, Done<void> done);
    void removeOwnFiles(const std::string& path, Done<void> done);

    // The folder kept up to date; setup::Folder is the one caller.
    void folderStatus(Done<FolderStatus> done);
    void folderSet(const std::filesystem::path& folder, const std::set<Part>& parts, Done<bool> done);
    void folderOff(Done<void> done);
    void folderWrite(Done<Wrote> done);
    // Writes the folder over a change from outside.
    void folderKeepMine(Done<Wrote> done);
    void folderTake(Done<void> done);

  private:
    enum class Kind : std::uint8_t {
      List,
      ExportPreview,
      ApplyPreview,
      OwnList,
      OwnPreview,
      Export,
      Apply,
      Keep,
      Undo,
      Restore,
      Steps,
      Step,
      Own,
      FolderStatus,
      FolderSet,
      FolderOff,
      FolderWrite,
      FolderKeepMine,
      FolderTake,
      Count
    };
    struct Slot {
      LatestRequest latest;
      std::shared_ptr<std::atomic<bool>> cancel;
      bool busy = false;
    };

    template <typename T>
    void query(Kind kind, std::vector<std::string> args, std::chrono::seconds timeout,
               Result<T> (*parse)(const process::RunResult&), Done<T> done);
    void act(Kind kind, std::vector<std::string> args, std::chrono::seconds timeout, Done<void> done);
    template <typename T>
    void
    act(Kind kind, std::vector<std::string> args, std::chrono::seconds timeout,
        Result<T> (*parse)(const process::RunResult&), Done<T> done);
    void start(const std::vector<std::string>& args, process::RunOptions options,
               std::function<void(process::RunResult)> finished);
    [[nodiscard]] Slot& slot(Kind kind) { return m_slots[std::to_underlying(kind)]; }

    std::string m_helper;
    std::shared_ptr<void> m_alive = std::make_shared<char>();
    std::array<Slot, std::to_underlying(Kind::Count)> m_slots;
  };

} // namespace setup
