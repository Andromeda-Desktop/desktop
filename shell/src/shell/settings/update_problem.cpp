#include "shell/settings/update_problem.h"

#include "util/string_utils.h"

#include <algorithm>
#include <array>
#include <string>
#include <utility>

namespace settings {
  namespace {

    // In order: a message can carry several of these, and the first names the cause.
    UpdateProblem fromMessage(std::string_view message) {
      const std::string text = StringUtils::toLower(message);
      const auto has = [&text](const auto& words) {
        return std::ranges::any_of(words, [&text](std::string_view word) { return text.contains(word); });
      };
      if (has(std::array<std::string_view, 2>{"not authorized", "authorization prompt was dismissed"})) {
        return UpdateProblem::SignInCancelled;
      }
      if (has(std::array<std::string_view, 1>{"the update service stopped"})) {
        return UpdateProblem::ServiceUnavailable;
      }
      if (has(std::array<std::string_view, 9>{
              "pgp signature", "required signature", "invalid or corrupted", "unknown trust", "marginal trust",
              "from keyring", "gpg error", "no_pubkey", "is not signed"
          })) {
        return UpdateProblem::BadSignature;
      }
      if (has(std::array<std::string_view, 4>{
              "no space left on device", "not enough free disk space", "not enough free space", "too full"
          })) {
        return UpdateProblem::DiskFull;
      }
      if (has(std::array<std::string_view, 3>{"unable to lock", "could not get lock", "already runs"})) {
        return UpdateProblem::Busy;
      }
      if (has(std::array<std::string_view, 5>{
              "resolve host", "could not resolve", "name resolution", "failed to lookup address",
              "network is unreachable"
          })) {
        return UpdateProblem::NoInternet;
      }
      if (has(std::array<std::string_view, 11>{
              "failed retrieving file", "failed to retrieve", "failed to synchronize", "failed to fetch",
              "cannot fetch updates", "connection refused", "connection reset", "operation too slow", "timed out",
              "timeout was reached", "requested url returned error"
          })) {
        return UpdateProblem::ServerUnreachable;
      }
      return UpdateProblem::Other;
    }

  } // namespace

  UpdateProblem updateProblem(std::string_view errorName, std::string_view message) {
    static constexpr std::array<std::string_view, 4> kSignIn{
        "org.freedesktop.PolicyKit1.Error.Cancelled", "org.freedesktop.PolicyKit1.Error.NotAuthorized",
        "org.freedesktop.DBus.Error.AccessDenied", "org.freedesktop.DBus.Error.InteractiveAuthorizationRequired"
    };
    static constexpr std::array<std::string_view, 8> kService{
        "org.freedesktop.DBus.Error.ServiceUnknown",  "org.freedesktop.DBus.Error.NameHasNoOwner",
        "org.freedesktop.DBus.Error.NoReply",         "org.freedesktop.DBus.Error.Timeout",
        "org.freedesktop.DBus.Error.Disconnected",    "org.freedesktop.DBus.Error.UnknownObject",
        "org.freedesktop.DBus.Error.UnknownMethod",   "org.freedesktop.DBus.Error.UnknownInterface"
    };
    static constexpr std::array<std::pair<std::string_view, UpdateProblem>, 6> kStore{{
        {"network", UpdateProblem::NoInternet}, {"timeout", UpdateProblem::ServerUnreachable},
        {"space", UpdateProblem::DiskFull}, {"signature", UpdateProblem::BadSignature},
        {"denied", UpdateProblem::SignInCancelled}, {"busy", UpdateProblem::Busy},
    }};
    if (const auto known = std::ranges::find(kStore, errorName, &std::pair<std::string_view, UpdateProblem>::first);
        known != kStore.end()) {
      return known->second;
    }
    if (std::ranges::contains(kSignIn, errorName)) {
      return UpdateProblem::SignInCancelled;
    }
    if (std::ranges::contains(kService, errorName) || errorName.starts_with("org.freedesktop.DBus.Error.Spawn.")
        || errorName.starts_with("org.freedesktop.systemd1.")) {
      return UpdateProblem::ServiceUnavailable;
    }
    return fromMessage(message);
  }

  UpdateProblemText updateProblemText(UpdateProblem problem) {
    switch (problem) {
    case UpdateProblem::ServiceUnavailable:
      return {"settings.update.problem.service.title", "settings.update.problem.service.body"};
    case UpdateProblem::NoInternet:
      return {"settings.update.problem.offline.title", "settings.update.problem.offline.body"};
    case UpdateProblem::ServerUnreachable:
      return {"settings.update.problem.server.title", "settings.update.problem.server.body"};
    case UpdateProblem::DiskFull:
      return {"settings.update.problem.disk.title", "settings.update.problem.disk.body"};
    case UpdateProblem::Busy:
      return {"settings.update.problem.busy.title", "settings.update.problem.busy.body"};
    case UpdateProblem::SignInCancelled:
      return {"settings.update.problem.sign-in.title", "settings.update.problem.sign-in.body"};
    case UpdateProblem::BadSignature:
      return {"settings.update.problem.signature.title", "settings.update.problem.signature.body"};
    case UpdateProblem::Other:
      break;
    }
    return {{}, "settings.update.problem.other.body"};
  }

} // namespace settings
