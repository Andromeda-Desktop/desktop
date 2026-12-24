#include "shell/setup/setup_import_model.h"

#include <algorithm>
#include <utility>

namespace setup {
  namespace {

    // Parts tied to this computer, what needs a password of its own and commands start off.
    constexpr auto kOnAtFirst = {Part::Look, Part::Desktop, Part::Input, Part::App, Part::Apps};

    std::size_t missing(const Plan& plan) {
      if (!plan.apps.has_value()) {
        return 0;
      }
      std::size_t out = 0;
      for (const auto* list : {&plan.apps->repo, &plan.apps->tools, &plan.apps->aur, &plan.apps->flatpak}) {
        out += static_cast<std::size_t>(std::ranges::count(*list, true, &AppName::missing));
      }
      return out;
    }

    bool offers(const Ready& ready, const std::string& key) {
      const auto it = std::ranges::find(ready.plan.commands, key, &Command::key);
      return it != ready.plan.commands.end() && ready.changes(listOf(*it)) > 0;
    }

    // Commands and your own files are switched on one by one.
    bool oneByOne(Part part) { return part == Part::Command || part == Part::Files; }

  } // namespace

  Part listOf(const Command& command) { return command.own.has_value() ? Part::Files : Part::Command; }

  std::size_t Ready::changes(Part part) const {
    // Apps are no setting: what an import changes is what is not installed yet.
    if (part == Part::Apps) {
      return missing(plan);
    }
    const auto it = plan.parts.find(part);
    return it == plan.parts.end() ? 0 : it->second.changes;
  }

  bool Ready::partOn(Part part) const {
    if (oneByOne(part)) {
      return std::ranges::any_of(plan.commands, [this, part](const Command& command) {
        return listOf(command) == part && commands.contains(command.key());
      });
    }
    return parts.contains(part) && changes(part) > 0;
  }

  bool Ready::canApply() const {
    return !refreshing
        && (!commands.empty()
            || std::ranges::any_of(plan.parts, [this](const auto& part) { return partOn(part.first); }));
  }

  LatestRequest::Ticket ImportModel::open() {
    m_state = Reading{};
    return m_preview.begin();
  }

  std::optional<LatestRequest::Ticket> ImportModel::setMode(Mode mode) {
    auto* ready = std::get_if<Ready>(&m_state);
    if (ready == nullptr || ready->mode == mode) {
      return std::nullopt;
    }
    ready->mode = mode;
    ready->refreshing = true;
    return m_preview.begin();
  }

  bool ImportModel::previewed(LatestRequest::Ticket ticket, Result<Plan> plan) {
    if (!m_preview.current(ticket)) {
      return false;
    }
    m_preview.cancel();
    if (!plan.has_value()) {
      m_state = Refused{std::move(plan.error())};
    } else if (auto* ready = std::get_if<Ready>(&m_state)) {
      ready->plan = std::move(*plan);
      ready->refreshing = false;
      std::erase_if(ready->commands, [ready](const std::string& key) { return !offers(*ready, key); });
    } else if (plan->changes.empty() && missing(*plan) == 0) {
      m_state = Same{};
    } else {
      m_state = Ready{.plan = std::move(*plan), .parts = kOnAtFirst, .commands = {}};
    }
    return true;
  }

  bool ImportModel::setPart(Part part, bool on) {
    auto* ready = std::get_if<Ready>(&m_state);
    if (ready == nullptr || ready->changes(part) == 0) {
      return false;
    }
    if (oneByOne(part)) {
      for (const Command& command : ready->plan.commands) {
        if (listOf(command) != part) {
          continue;
        }
        if (on) {
          ready->commands.insert(command.key());
        } else {
          ready->commands.erase(command.key());
        }
      }
    } else if (on) {
      ready->parts.insert(part);
    } else {
      ready->parts.erase(part);
    }
    return true;
  }

  bool ImportModel::setCommand(const std::string& key, bool on) {
    auto* ready = std::get_if<Ready>(&m_state);
    if (ready == nullptr || !offers(*ready, key)) {
      return false;
    }
    if (on) {
      ready->commands.insert(key);
    } else {
      ready->commands.erase(key);
    }
    return true;
  }

  std::optional<ApplyRequest> ImportModel::apply(const std::filesystem::path& source) {
    const Ready* ready = std::get_if<Ready>(&m_state);
    if (const auto* failed = std::get_if<Failed>(&m_state)) {
      ready = &failed->ready;
    }
    if (ready == nullptr || !ready->canApply()) {
      return std::nullopt;
    }
    ApplyRequest request{.source = source, .parts = {}, .commands = {}, .mode = ready->mode};
    for (const Part part : ready->parts) {
      if (!oneByOne(part) && ready->partOn(part)) {
        request.parts.push_back(part);
      }
    }
    request.commands.assign(ready->commands.begin(), ready->commands.end());
    Ready kept = *ready;
    m_state = Applying{std::move(kept)};
    return request;
  }

  bool ImportModel::applied(Result<void> result) {
    auto* applying = std::get_if<Applying>(&m_state);
    if (applying == nullptr) {
      return false;
    }
    if (result.has_value()) {
      m_state = Done{};
    } else {
      Ready ready = std::move(applying->ready);
      m_state = Failed{.error = std::move(result.error()), .ready = std::move(ready)};
    }
    return true;
  }

  void ImportModel::dismissFailure() {
    if (auto* failed = std::get_if<Failed>(&m_state)) {
      Ready ready = std::move(failed->ready);
      m_state = std::move(ready);
    }
  }

} // namespace setup
