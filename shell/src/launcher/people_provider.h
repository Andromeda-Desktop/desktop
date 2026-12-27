#pragma once

#include "launcher/launcher_provider.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

// "Switch to Asha": the computer's other people, by name.
class PeopleProvider : public LauncherProvider {
public:
  struct Person {
    std::string login;
    std::string name;
    std::string picture; // empty = the initial on the person's colour
    std::string initial;
    std::uint32_t color = 0; // packed 0xRRGGBBAA
    bool loggedIn = false;
  };

  using People = std::function<std::vector<Person>()>;
  using SwitchUser = std::function<void(const std::string& login, const std::string& name)>;

  PeopleProvider(People people, SwitchUser switchUser);

  [[nodiscard]] std::string_view defaultPrefix() const override { return "switch"; }
  [[nodiscard]] std::string_view id() const override { return "People"; }
  [[nodiscard]] std::string displayName() const override;
  [[nodiscard]] std::string_view defaultGlyphName() const override { return "users"; }
  [[nodiscard]] bool defaultIncludeInGlobalSearch() const override { return true; }

  [[nodiscard]] std::vector<LauncherResult> query(std::string_view text) const override;
  [[nodiscard]] std::optional<LauncherResult> resultById(const std::string& id) const override;
  bool activate(const LauncherResult& result) override;

private:
  People m_people;
  SwitchUser m_switchUser;
};
