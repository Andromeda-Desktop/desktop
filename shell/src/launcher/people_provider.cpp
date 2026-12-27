#include "launcher/people_provider.h"

#include "i18n/i18n.h"
#include "util/fuzzy_match.h"
#include "util/string_utils.h"

#include <algorithm>
#include <format>
#include <utility>

PeopleProvider::PeopleProvider(People people, SwitchUser switchUser)
    : m_people(std::move(people)), m_switchUser(std::move(switchUser)) {}

std::string PeopleProvider::displayName() const { return i18n::tr("launcher.providers.people.title"); }

std::vector<LauncherResult> PeopleProvider::query(std::string_view text) const {
  const std::string query = StringUtils::toLower(StringUtils::trim(text));
  std::vector<LauncherResult> results;
  for (const Person& person : m_people()) {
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
    result.avatarInitial = person.initial;
    result.avatarColor = person.color;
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
  const std::vector<Person> others = m_people();
  const auto person = std::ranges::find(others, result.id, &Person::login);
  if ((!result.providerId.empty() && result.providerId != id()) || person == others.end()) {
    return false;
  }
  m_switchUser(person->login, person->name);
  return true;
}
