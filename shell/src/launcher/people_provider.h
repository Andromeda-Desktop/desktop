#pragma once

#include "launcher/launcher_provider.h"

#include <functional>
#include <string>

class PeopleService;

// "Switch to Asha": the computer's other people, by name.
class PeopleProvider : public LauncherProvider {
public:
  using SwitchUser = std::function<void(const std::string& login, const std::string& name)>;

  PeopleProvider(const PeopleService& people, SwitchUser switchUser);

  [[nodiscard]] std::string_view defaultPrefix() const override { return "switch"; }
  [[nodiscard]] std::string_view id() const override { return "People"; }
  [[nodiscard]] std::string displayName() const override;
  [[nodiscard]] std::string_view defaultGlyphName() const override { return "users"; }
  [[nodiscard]] bool defaultIncludeInGlobalSearch() const override { return true; }

  [[nodiscard]] std::vector<LauncherResult> query(std::string_view text) const override;
  [[nodiscard]] std::optional<LauncherResult> resultById(const std::string& id) const override;
  bool activate(const LauncherResult& result) override;

private:
  const PeopleService& m_people;
  SwitchUser m_switchUser;
};
