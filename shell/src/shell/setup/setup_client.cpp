#include "shell/setup/setup_client.h"

#include "core/deferred_call.h"
#include "i18n/i18n.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <stdexcept>

namespace setup {
  namespace {

    using Json = nlohmann::json;
    using std::chrono::seconds;

    constexpr std::array<std::string_view, 9> kPartIds{
        "look", "desktop", "input", "app", "apps", "files", "machine", "system", "command"
    };
    constexpr std::array<std::string_view, 5> kStepIds{"language", "timezone", "packages", "flatpak", "by_hand"};
    constexpr std::array<std::string_view, 5> kPhases{"waiting", "running", "done", "failed", "skipped"};
    constexpr std::array<std::string_view, 4> kReasonsForTimer{"display", "input", "machine", "scale"};

    Error ours(std::string code) {
      return Error{.code = code, .message = i18n::tr("settings.setup.errors." + code), .hint = {}};
    }

    Result<Json> envelope(const process::RunResult& run) {
      if (run.timedOut) {
        return std::unexpected(ours("timeout"));
      }
      const Json reply = Json::parse(run.out, nullptr, false);
      if (!reply.is_object()) {
        return std::unexpected(ours(run.exitCode == 127 && run.out.empty() ? "missing" : "bad-reply"));
      }
      try {
        if (reply.at("ok").get<bool>()) {
          return reply.at("data");
        }
        const Json& error = reply.at("error");
        return std::unexpected(Error{
            .code = error.at("code").get<std::string>(),
            .message = error.at("message").get<std::string>(),
            .hint = error.at("hint").get<std::string>(),
        });
      } catch (const Json::exception&) {
        return std::unexpected(ours("bad-reply"));
      }
    }

    template <typename T, typename Read> Result<T> parsed(const process::RunResult& run, Read read) {
      const Result<Json> data = envelope(run);
      if (!data.has_value()) {
        return std::unexpected(data.error());
      }
      try {
        return read(*data);
      } catch (const std::exception&) {
        return std::unexpected(ours("bad-reply"));
      }
    }

    Part requiredPart(const std::string& id) {
      if (const auto part = partFromId(id); part.has_value()) {
        return *part;
      }
      throw std::runtime_error("unknown part");
    }

    // An RFC 3339 time as TOML writes it: a file's creation time.
    std::int64_t readTime(const Json& value) {
      const std::string text = value.get<std::string>();
      std::tm parts{};
      const char* rest = ::strptime(text.c_str(), "%Y-%m-%dT%H:%M:%S", &parts);
      if (rest == nullptr) {
        throw std::runtime_error("not a time");
      }
      std::int64_t at = ::timegm(&parts);
      std::string_view zone = rest;
      if (zone.starts_with('.')) {
        zone.remove_prefix(std::min(zone.find_first_not_of("0123456789", 1), zone.size()));
      }
      if (zone.size() == 6 && (zone[0] == '+' || zone[0] == '-') && zone[3] == ':') {
        const int minutes = std::stoi(std::string(zone.substr(1, 2))) * 60 + std::stoi(std::string(zone.substr(4, 2)));
        at -= (zone[0] == '+' ? 1 : -1) * minutes * 60;
      } else if (zone != "Z") {
        throw std::runtime_error("not a time");
      }
      return at;
    }

    std::string text(const Json& object, const char* key) { return object.at(key).get<std::string>(); }

    std::vector<LeftOut> readLeftOut(const Json& list) {
      std::vector<LeftOut> out;
      for (const Json& item : list) {
        out.push_back({.owner = text(item, "owner"), .path = text(item, "path"), .reason = text(item, "reason")});
      }
      return out;
    }

    // A line of an own entry's text: "~/<path>, N bytes, new|replaced".
    OwnFile readOwnFile(std::string_view line) {
      const auto last = line.rfind(", ");
      const auto size = last == std::string_view::npos ? last : line.rfind(", ", last - 1);
      if (size == std::string_view::npos) {
        throw std::runtime_error("not a file line");
      }
      const std::string_view state = line.substr(last + 2);
      const std::string_view count = line.substr(size + 2, last - size - 2);
      OwnFile file{.path = std::string(line.substr(0, size))};
      const auto [end, error] = std::from_chars(count.data(), count.data() + count.size(), file.bytes);
      if (error != std::errc{} || std::string_view(end, count.data() + count.size()) != " bytes"
          || (state != "new" && state != "replaced")) {
        throw std::runtime_error("not a file line");
      }
      file.replaced = state == "replaced";
      return file;
    }

    Command readCommand(const Json& item) {
      Command command{.owner = text(item, "owner"), .path = text(item, "path"), .text = text(item, "text")};
      if (item.contains("folder")) {
        OwnBrings brings{.folder = item.at("folder").get<bool>()};
        for (std::size_t at = 0; at < command.text.size();) {
          const std::size_t end = std::min(command.text.find('\n', at), command.text.size());
          brings.files.push_back(readOwnFile(std::string_view(command.text).substr(at, end - at)));
          at = end + 1;
        }
        if (brings.files.size() != item.at("files").get<std::size_t>()) {
          throw std::runtime_error("files and lines differ");
        }
        command.own = std::move(brings);
      }
      return command;
    }

    template <typename E, std::size_t N> E named(const std::array<std::string_view, N>& names, const std::string& name) {
      const auto* it = std::ranges::find(names, name);
      if (it == names.end()) {
        throw std::runtime_error("unknown name");
      }
      return static_cast<E>(it - names.begin());
    }

    std::vector<AppName> readApps(const Json& list) {
      std::vector<AppName> out;
      for (const Json& item : list) {
        out.push_back({.name = text(item, "name"), .missing = item.at("missing").get<bool>()});
      }
      return out;
    }

    std::string joined(const std::vector<Part>& parts) {
      std::string out;
      for (const Part part : parts) {
        out += (out.empty() ? "" : ",") + std::string(partId(part));
      }
      return out;
    }

  } // namespace

  std::string_view partId(Part part) { return kPartIds[std::to_underlying(part)]; }
  std::string_view stepName(StepId id) { return kStepIds[std::to_underlying(id)]; }
  std::string_view phaseName(StepPhase phase) { return kPhases[std::to_underlying(phase)]; }

  std::optional<Part> partFromId(std::string_view id) {
    const auto* it = std::ranges::find(kPartIds, id);
    return it == kPartIds.end() ? std::nullopt : std::optional(static_cast<Part>(it - kPartIds.begin()));
  }

  Result<std::vector<Entry>> parseList(const process::RunResult& run) {
    return parsed<std::vector<Entry>>(run, [](const Json& data) {
      std::vector<Entry> entries;
      for (const Json& item : data.get<Json::array_t>()) {
        Entry entry{
            .number = item.at("number").get<std::int64_t>(),
            .name = text(item, "name"),
            .applied = item.at("applied").get<std::int64_t>(),
            .current = item.at("current").get<bool>(),
            // The key is there only when steps are not over.
            .pending = item.value("pending", false),
        };
        const std::string state = text(item, "state");
        if (state == "switched") {
          entry.state = State::Switched;
        } else if (state != "kept") {
          throw std::runtime_error("unknown state");
        }
        if (item.at("timed").get<bool>()) {
          entry.deadline = item.at("deadline").get<std::int64_t>();
          entry.because = item.at("because").get<std::vector<std::string>>();
          for (const std::string& reason : entry.because) {
            if (!std::ranges::contains(kReasonsForTimer, reason)) {
              throw std::runtime_error("unknown reason");
            }
          }
        }
        if (const Json& from = item.at("from"); from.contains("restore")) {
          entry.restored = from.at("restore").at("applied").get<std::int64_t>();
        } else if (!from.contains("import")) {
          throw std::runtime_error("unknown origin");
        }
        entries.push_back(std::move(entry));
      }
      return entries;
    });
  }

  Result<ExportPreview> parseExportPreview(const process::RunResult& run) {
    return parsed<ExportPreview>(run, [](const Json& data) {
      ExportPreview out;
      for (const auto& [id, value] : data.at("parts").get<Json::object_t>()) {
        ExportPart part{
            .settings = value.at("settings").get<std::size_t>(),
            .files = value.at("files").get<std::size_t>(),
        };
        for (const Json& item : value.at("paths")) {
          part.paths.push_back({.owner = text(item, "owner"), .path = text(item, "path")});
        }
        out.parts.emplace(requiredPart(id), std::move(part));
      }
      out.leftOut = readLeftOut(data.at("left_out"));
      for (const Json& item : data.at("commands")) {
        out.commands.push_back(readCommand(item));
      }
      out.images = data.at("images").get<std::size_t>();
      out.bytes = data.at("bytes").get<std::uint64_t>();
      return out;
    });
  }

  Result<Plan> parsePlan(const process::RunResult& run) {
    return parsed<Plan>(run, [](const Json& data) {
      Plan plan;
      const Json& head = data.at("setup");
      plan.name = text(head, "name");
      if (!head.at("created").is_null()) {
        plan.created = readTime(head.at("created"));
      }
      plan.andromeda = text(head, "andromeda");
      for (const auto& [id, value] : data.at("parts").get<Json::object_t>()) {
        plan.parts.emplace(requiredPart(id), PartPlan{
            .changes = value.at("changes").get<std::size_t>(),
            .defaults = value.at("defaults").get<std::size_t>(),
        });
      }
      for (const Json& item : data.at("changes")) {
        plan.changes.push_back({
            .part = requiredPart(text(item, "part")),
            .owner = text(item, "owner"),
            .path = text(item, "path"),
            .old = item.at("old"),
            .now = item.at("new"),
        });
      }
      for (const Json& item : data.at("commands")) {
        Command command = readCommand(item);
        command.taken = item.at("taken").get<bool>();
        plan.commands.push_back(std::move(command));
      }
      plan.leftOut = readLeftOut(data.at("left_out"));
      for (const Json& item : data.at("not_applied")) {
        plan.notApplied.push_back({.owner = text(item, "owner"), .path = text(item, "path")});
      }
      plan.pictures = data.at("pictures").get<std::map<std::string, std::string>>();
      if (data.contains("apps")) {
        const Json& apps = data.at("apps");
        plan.apps = Apps{
            .repo = readApps(apps.at("repo")),
            .tools = readApps(apps.at("tools")),
            .aur = readApps(apps.at("aur")),
            .flatpak = readApps(apps.at("flatpak")),
        };
      }
      return plan;
    });
  }

  Result<OwnList>parseOwnList(const process::RunResult& run) {
    return parsed<OwnList>(run, [](const Json& data) {
      OwnList out;
      for (const Json& item : data.at("entries")) {
        out.entries.push_back({
            .path = text(item, "path"),
            .folder = item.at("folder").get<bool>(),
            .files = item.at("files").get<std::size_t>(),
            .bytes = item.at("bytes").get<std::uint64_t>(),
            .missing = item.at("missing").get<bool>(),
        });
      }
      out.leftOut = readLeftOut(data.at("left_out"));
      out.bytes = data.at("bytes").get<std::uint64_t>();
      out.limit = data.at("limit").get<std::uint64_t>();
      return out;
    });
  }

  Result<StepList> parseSteps(const process::RunResult& run) {
    return parsed<StepList>(run, [](const Json& data) {
      StepList out{.number = data.at("number").get<std::int64_t>(), .steps = {}};
      for (const Json& item : data.at("steps")) {
        Step step{
            .id = named<StepId>(kStepIds, text(item, "id")),
            .phase = named<StepPhase>(kPhases, text(item, "state")),
        };
        if (step.id == StepId::Language || step.id == StepId::Timezone) {
          step.old = item.at("old").is_null() ? std::string{} : text(item, "old");
          step.now = text(item, "new");
        } else {
          step.names = item.at("names").get<std::vector<std::string>>();
        }
        step.message = item.value("message", std::string{});
        out.steps.push_back(std::move(step));
      }
      return out;
    });
  }

  Result<Restored> parseRestore(const process::RunResult& run) {
    return parsed<Restored>(run, [](const Json& data) {
      Restored out;
      if (!data.at("number").is_null()) {
        out.number = data.at("number").get<std::int64_t>();
      }
      // Each of the two is there only when it says something.
      out.stays = data.value("stays", std::vector<std::string>{});
      out.skipped = data.value("skipped", std::size_t{0});
      return out;
    });
  }

  Result<FolderStatus> parseFolderStatus(const process::RunResult& run) {
    return parsed<FolderStatus>(run, [](const Json& data) {
      FolderStatus out;
      if (!data.at("path").is_null()) {
        out.path = text(data, "path");
      }
      for (const Json& id : data.at("parts")) {
        out.parts.insert(requiredPart(id.get<std::string>()));
      }
      out.outside = data.at("outside").get<std::vector<std::string>>();
      if (const Json& error = data.at("error"); !error.is_null()) {
        out.error = Error{.code = text(error, "code"), .message = text(error, "message"), .hint = text(error, "hint")};
      }
      for (const Json& file : data.at("watch").at("files")) {
        out.watch.files.emplace(file.get<std::string>());
      }
      for (const Json& folder : data.at("watch").at("folders")) {
        out.watch.folders.emplace(folder.get<std::string>());
      }
      return out;
    });
  }

  Result<Wrote> parseFolderWrite(const process::RunResult& run) {
    return parsed<Wrote>(run, [](const Json& data) {
      const std::string wrote = text(data, "wrote");
      constexpr std::array<std::string_view, 5> kWrote{"written", "same", "off", "waiting", "outside"};
      const auto* it = std::ranges::find(kWrote, wrote);
      if (it == kWrote.end()) {
        throw std::runtime_error("unknown outcome");
      }
      return static_cast<Wrote>(it - kWrote.begin());
    });
  }

  Result<bool> parseFolderSet(const process::RunResult& run) {
    return parsed<bool>(run, [](const Json& data) { return data.at("outside").get<bool>(); });
  }

  Result<void> parseDone(const process::RunResult& run) {
    const Result<Json> data = envelope(run);
    if (!data.has_value()) {
      return std::unexpected(data.error());
    }
    return {};
  }

  std::string Client::defaultHelper() {
#ifndef NDEBUG
    if (const char* path = std::getenv("ANDROMEDA_SETUP_HELPER"); path != nullptr && *path != '\0') {
      return path;
    }
#endif
    return "/usr/lib/andromeda/andromeda-setup";
  }

  Client::Client(std::string helper) : m_helper(std::move(helper)) {}

  Client::~Client() { cancelPreviews(); }

  void Client::list(Done<std::vector<Entry>> done) {
    query<std::vector<Entry>>(Kind::List, {"list"}, seconds(10), &parseList, std::move(done));
  }

  void Client::previewExport(const std::set<Part>& parts, Done<ExportPreview> done) {
    query<ExportPreview>(
        Kind::ExportPreview, {"export", "--dry-run", "--parts", joined({parts.begin(), parts.end()})}, seconds(60),
        &parseExportPreview, std::move(done)
    );
  }

  void Client::previewApply(
      const std::filesystem::path& source, Mode mode, const std::filesystem::path& pictures, Done<Plan> done
  ) {
    // `all` is every part the file has: a part that is left out has no count, and one it lacks is refused by name.
    std::vector<std::string> args{
        "apply", source.string(), "--dry-run", "--parts", "all", "--pictures", pictures.string()
    };
    if (mode == Mode::Add) {
      args.emplace_back("--add");
    }
    query<Plan>(Kind::ApplyPreview, std::move(args), seconds(60), &parsePlan, std::move(done));
  }

  void Client::ownFiles(Done<OwnList> done) {
    query<OwnList>(Kind::OwnList, {"own-files", "list"}, seconds(30), &parseOwnList, std::move(done));
  }

  void Client::previewOwnFiles(Done<ExportPreview> done) {
    query<ExportPreview>(
        Kind::OwnPreview, {"export", "--dry-run", "--parts", std::string(partId(Part::Files))}, seconds(60),
        &parseExportPreview, std::move(done)
    );
  }

  void Client::addOwnFiles(const std::filesystem::path& path, Done<void> done) {
    act(Kind::Own, {"own-files", "add", path.string()}, seconds(30), std::move(done));
  }

  void Client::removeOwnFiles(const std::string& path, Done<void> done) {
    act(Kind::Own, {"own-files", "remove", path}, seconds(30), std::move(done));
  }

  void Client::cancelPreviews() {
    for (const Kind kind : {Kind::ExportPreview, Kind::ApplyPreview, Kind::OwnList, Kind::OwnPreview}) {
      Slot& preview = slot(kind);
      preview.latest.cancel();
      if (preview.cancel != nullptr) {
        preview.cancel->store(true);
      }
    }
  }

  void Client::cancelExportPreview() {
    Slot& preview = slot(Kind::ExportPreview);
    preview.latest.cancel();
    if (preview.cancel != nullptr) {
      preview.cancel->store(true);
    }
  }

  void Client::writeExport(
      const std::filesystem::path& target, const std::string& name, const std::set<Part>& parts, bool overwrite,
      Done<void> done
  ) {
    std::vector<std::string> args{"export", "--name", name, "--parts", joined({parts.begin(), parts.end()})};
    if (overwrite) {
      args.emplace_back("--force");
    }
    args.push_back(target.string());
    act(Kind::Export, std::move(args), seconds(120), std::move(done));
  }

  void Client::apply(const ApplyRequest& request, Done<void> done) {
    std::vector<std::string> args{"apply", request.source.string(), "--parts", joined(request.parts)};
    if (request.mode == Mode::Add) {
      args.emplace_back("--add");
    }
    for (const std::string& command : request.commands) {
      args.emplace_back("--command");
      args.push_back(command);
    }
    act(Kind::Apply, std::move(args), seconds(120), std::move(done));
  }

  void Client::keep(Done<StepList> done) {
    act<StepList>(Kind::Keep, {"keep"}, seconds(30), &parseSteps, std::move(done));
  }

  void Client::undo(Done<void> done) { act(Kind::Undo, {"undo"}, seconds(30), std::move(done)); }

  void Client::restore(std::int64_t number, Done<Restored> done) {
    act<Restored>(
        Kind::Restore, {"restore", std::to_string(number)}, seconds(60), &parseRestore, std::move(done)
    );
  }

  void Client::steps(std::int64_t number, Done<StepList> done) {
    query<StepList>(Kind::Steps, {"steps", std::to_string(number)}, seconds(30), &parseSteps, std::move(done));
  }

  void Client::step(
      std::int64_t number, StepId id, StepPhase phase, const std::string& message, Done<StepList> done
  ) {
    std::vector<std::string> args{
        "step", std::to_string(number), std::string(stepName(id)), std::string(phaseName(phase))
    };
    if (phase == StepPhase::Failed) {
      args.emplace_back("--message");
      args.push_back(message);
    }
    act<StepList>(Kind::Step, std::move(args), seconds(30), &parseSteps, std::move(done));
  }

  template <typename T>
  void Client::query(
      Kind kind, std::vector<std::string> args, std::chrono::seconds timeout,
      Result<T> (*parse)(const process::RunResult&), Done<T> done
  ) {
    Slot& requests = slot(kind);
    if (requests.cancel != nullptr) {
      requests.cancel->store(true);
    }
    requests.cancel = std::make_shared<std::atomic<bool>>(false);
    const LatestRequest::Ticket ticket = requests.latest.begin();
    start(
        args, {.timeout = timeout, .cancel = requests.cancel},
        [this, kind, ticket, parse, done = std::move(done)](process::RunResult run) {
          if (slot(kind).latest.current(ticket)) {
            done(parse(run));
          }
        }
    );
  }

  void Client::folderStatus(Done<FolderStatus> done) {
    query<FolderStatus>(Kind::FolderStatus, {"folder", "status"}, seconds(30), &parseFolderStatus, std::move(done));
  }

  void Client::folderSet(const std::filesystem::path& folder, const std::set<Part>& parts, Done<bool> done) {
    act<bool>(
        Kind::FolderSet, {"folder", "set", folder.string(), "--parts", joined({parts.begin(), parts.end()})},
        seconds(120), &parseFolderSet, std::move(done)
    );
  }

  void Client::folderOff(Done<void> done) { act(Kind::FolderOff, {"folder", "off"}, seconds(30), std::move(done)); }

  void Client::folderWrite(Done<Wrote> done) {
    act<Wrote>(Kind::FolderWrite, {"folder", "write"}, seconds(120), &parseFolderWrite, std::move(done));
  }

  void Client::folderKeepMine(Done<Wrote> done) {
    act<Wrote>(Kind::FolderKeepMine, {"folder", "write", "--force"}, seconds(120), &parseFolderWrite, std::move(done));
  }

  void Client::folderTake(Done<void> done) { act(Kind::FolderTake, {"folder", "take"}, seconds(30), std::move(done)); }

  void Client::act(Kind kind, std::vector<std::string> args, std::chrono::seconds timeout, Done<void> done) {
    act<void>(kind, std::move(args), timeout, &parseDone, std::move(done));
  }

  template <typename T>
  void Client::act(
      Kind kind, std::vector<std::string> args, std::chrono::seconds timeout,
      Result<T> (*parse)(const process::RunResult&), Done<T> done
  ) {
    Slot& requests = slot(kind);
    if (requests.busy) {
      DeferredCall::callLaterIfAlive(m_alive, [done = std::move(done)] { done(std::unexpected(ours("busy"))); });
      return;
    }
    requests.busy = true;
    start(args, {.timeout = timeout}, [this, kind, parse, done = std::move(done)](process::RunResult run) {
      slot(kind).busy = false;
      done(parse(run));
    });
  }

  void Client::start(
      const std::vector<std::string>& args, process::RunOptions options,
      std::function<void(process::RunResult)> finished
  ) {
    std::vector<std::string> command{m_helper};
    command.insert(command.end(), args.begin(), args.end());
    command.emplace_back("--json");
    const bool started = process::runAsync(
        command,
        process::RunCallbacks{
            .onExit =
                [alive = std::weak_ptr<void>(m_alive), finished](process::RunResult run) {
                  // On the process worker thread: the answer is read on the main loop.
                  DeferredCall::callLaterIfAlive(alive, [finished, run = std::move(run)] { finished(run); });
                },
        },
        std::move(options)
    );
    if (!started) {
      DeferredCall::callLaterIfAlive(m_alive, [finished] { finished(process::RunResult{.exitCode = 127}); });
    }
  }

} // namespace setup
