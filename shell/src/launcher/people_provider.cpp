#include "launcher/people_provider.h"

#include "dbus/andromeda/people_service.h"
#include "i18n/i18n.h"
#include "shell/auth/person_avatar.h"
#include "util/fuzzy_match.h"
#include "util/string_utils.h"

#include <algorithm>
#include <format>
#include <utility>

PeopleProvider::PeopleProvider(PeopleService& people, std::function<void(std::string)> showToast)
    : m_people(people), m_showToast(std::move(showToast)) {}

std::string PeopleProvider::displayName() const { return i18n::tr("launcher.providers.people.title"); }

std::vector<LauncherResult> PeopleProvider::query(std::string_view text) const {
  const std::string query = StringUtils::toLower(StringUtils::trim(text));
  std::vector<LauncherResult> results;
  for (const AuthPerson& person : authPeople(&m_people)) {
    double score = 0.0;
    if (!query.empty()) {
      // A name finds the person; "switch user" and "log in as" find everyone.
      score = std::max(
          FuzzyMatch::score(query, StringUtils::toLower(std::format("{} {}", person.name, person.login))),
          FuzzyMatch::score(query, StringUtils::toLower(std::format("switch user to {} log in as", person.name)))
      );
      if (!FuzzyMatch::isMatch(score)) {
        continue;
      }
    }
    LauncherResult result;
    result.id = person.login;
    result.title = i18n::tr("launcher.providers.people.switch-to", "name", person.name);
    result.subtitle = person.loggedIn ? i18n::tr("lockscreen.people.logged-in") : std::string{};
    result.glyphName = "user";
    result.iconPath = person.picture;
    result.avatarInitial = personInitial(person.name);
    result.avatarColor = personColorHex(person.login);
    result.score = score;
    results.push_back(std::move(result));
  }
  std::ranges::stable_sort(results, std::greater{}, &LauncherResult::score);
  return results;
}

std::optional<LauncherResult> PeopleProvider::resultById(const std::string& id) const {
  return resultWithId(query({}), id);
}

bool PeopleProvider::activate(const LauncherResult& result) {
  const auto& others = m_people.others();
  const auto person = std::ranges::find(others, result.id, &PeopleService::Person::login);
  if ((!result.providerId.empty() && result.providerId != id()) || person == others.end()) {
    return false;
  }
  m_people.switchTo(person->login, [toast = m_showToast, name = person->name](const std::string&) {
    toast(i18n::tr("lockscreen.people.failed", "name", name));
  });
  return true;
}
