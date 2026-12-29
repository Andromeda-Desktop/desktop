#include "view/opening_rules.h"

#include <utility>

namespace andromeda {

  RuleIdentity RuleIdentityRef::copy() const {
    const auto text = [](const std::optional<std::string_view>& value) {
      return value ? std::optional<std::string>(*value) : std::nullopt;
    };
    return {.appId = text(appId), .title = text(title), .xdgTag = text(xdgTag), .contentType = contentType};
  }

  const ResolvedWindowRule*
  CurrentRules::find(uint64_t generation, const WindowRuleState& state, const RuleIdentityRef& identity) const {
    return m_generation == generation && m_state == state && identity == m_identity ? &m_rule : nullptr;
  }

  const ResolvedWindowRule& CurrentRules::store(
      ResolvedWindowRule rule, uint64_t generation, const WindowRuleState& state, const RuleIdentityRef& identity
  ) {
    m_rule = std::move(rule);
    m_generation = generation;
    m_state = state;
    m_identity = identity.copy();
    return m_rule;
  }

  void OpeningRules::open(ResolvedWindowRule rule, const RuleIdentityRef& identity, const WindowRuleState& state) {
    m_rule = std::move(rule);
    m_history.assign(1, m_rule);
    m_identity = identity.copy();
    m_state = state;
  }

  void OpeningRules::awaitLate(bool title, bool contentType) {
    m_namesSettled = !title;
    m_contentTypeSettled = !contentType;
  }

  void OpeningRules::settleNames(std::optional<std::string_view> appId, std::optional<std::string_view> title) {
    m_namesSettled = true;
    m_identity.appId = appId;
    m_identity.title = title;
  }

  void OpeningRules::settleContentType(ContentType contentType) {
    m_contentTypeSettled = true;
    m_identity.contentType = contentType;
  }

  void OpeningRules::choose(const ResolvedWindowRule& rule) {
    m_rule = rule;
    m_history.push_back(rule);
  }

  bool OpeningRules::unseenExtent(
      const ResolvedWindowRule& rule, const std::optional<int> ResolvedWindowRule::* pixels,
      const std::optional<double> ResolvedWindowRule::* fraction
  ) const {
    if (rule.*pixels) {
      return unseen(rule, pixels);
    }
    return (rule.*fraction).has_value() && noneBefore([&](const ResolvedWindowRule& before) {
             return !(before.*pixels).has_value() && before.*fraction == rule.*fraction;
           });
  }

  bool OpeningRules::unseenPlace(const ResolvedWindowRule& rule) const {
    return (rule.defaultOutput || rule.defaultWorkspace) && noneBefore([&](const ResolvedWindowRule& before) {
             return before.defaultOutput == rule.defaultOutput && before.defaultWorkspace == rule.defaultWorkspace;
           });
  }

  bool OpeningRules::unseenColumn(const ResolvedWindowRule& rule) const {
    return rule.defaultScrollingColumn.has_value() && noneBefore([&](const ResolvedWindowRule& before) {
             return before.defaultScrollingColumn == rule.defaultScrollingColumn
                 && before.defaultScrollingColumnOrder == rule.defaultScrollingColumnOrder;
           });
  }

} // namespace andromeda
