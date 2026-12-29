#pragma once

#include "settings/window_rule.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace andromeda {

  // What a window rule can match a window by. An absent text is not an empty one: only the latter matches a pattern
  // that accepts the empty string.
  struct RuleIdentity {
    std::optional<std::string> appId;
    std::optional<std::string> title;
    std::optional<std::string> xdgTag;
    ContentType contentType = ContentType::None;
  };

  // The same, read from the window without a copy.
  struct RuleIdentityRef {
    std::optional<std::string_view> appId;
    std::optional<std::string_view> title;
    std::optional<std::string_view> xdgTag;
    ContentType contentType = ContentType::None;

    [[nodiscard]] RuleIdentity copy() const;
    [[nodiscard]] bool operator==(const RuleIdentity& other) const {
      return appId == other.appId && title == other.title && xdgTag == other.xdgTag && contentType == other.contentType;
    }
  };

  // The rules that match a window now, kept until its identity, its state or the settings change.
  class CurrentRules {
  public:
    [[nodiscard]] const ResolvedWindowRule*
    find(uint64_t generation, const WindowRuleState& state, const RuleIdentityRef& identity) const;
    const ResolvedWindowRule&
    store(ResolvedWindowRule rule, uint64_t generation, const WindowRuleState& state, const RuleIdentityRef& identity);
    void invalidate() { m_generation = 0; }

  private:
    ResolvedWindowRule m_rule;
    uint64_t m_generation = 0; // 0 means never resolved
    RuleIdentity m_identity;
    WindowRuleState m_state;
  };

  // The scrolling column a rule names for a window.
  struct ColumnClaim {
    std::optional<std::string> name;
    std::optional<int> order;
    // True for the member that created its current named column: its own late width rule still applies after peers
    // joined.
    bool ownsExtent = false;
    // The display the column takes when the window opens in it.
    std::optional<ColumnDisplay> display;

    // The display is chosen again at every map, before anything reads it.
    void release() {
      name.reset();
      order.reset();
      ownsExtent = false;
    }
  };

  // The one-shot rules a window opened with. A title or content type that arrives late may still select some, and the
  // history of every resolution keeps an earlier value from replaying when identity signals go away and come back.
  class OpeningRules {
  public:
    void open(ResolvedWindowRule rule, const RuleIdentityRef& identity, const WindowRuleState& state);
    // Whether a late title or content type can still change the opening rules.
    void awaitLate(bool title, bool contentType);
    void settleNames(std::optional<std::string_view> appId, std::optional<std::string_view> title);
    void settleContentType(ContentType contentType);
    // Records `rule` as the latest resolution, once its unseen values were applied.
    void choose(const ResolvedWindowRule& rule);
    void clear() { *this = {}; }

    [[nodiscard]] const ResolvedWindowRule& rule() const { return m_rule; }
    [[nodiscard]] const RuleIdentity& identity() const { return m_identity; }
    [[nodiscard]] const WindowRuleState& state() const { return m_state; }
    [[nodiscard]] bool namesSettled() const { return m_namesSettled; }
    [[nodiscard]] bool contentTypeSettled() const { return m_contentTypeSettled; }

    // Whether `rule` sets the value and no earlier resolution had the same one.
    template <class T>
    [[nodiscard]] bool
    unseen(const ResolvedWindowRule& rule, const std::optional<T> ResolvedWindowRule::* member) const {
      return (rule.*member).has_value()
          && noneBefore([&](const ResolvedWindowRule& before) { return before.*member == rule.*member; });
    }
    // The same for an extent given in pixels or as a fraction.
    [[nodiscard]] bool unseenExtent(
        const ResolvedWindowRule& rule, const std::optional<int> ResolvedWindowRule::* pixels,
        const std::optional<double> ResolvedWindowRule::* fraction
    ) const;
    [[nodiscard]] bool unseenPlace(const ResolvedWindowRule& rule) const;
    [[nodiscard]] bool unseenColumn(const ResolvedWindowRule& rule) const;

  private:
    template <class Same> [[nodiscard]] bool noneBefore(const Same& same) const {
      for (const ResolvedWindowRule& before : m_history) {
        if (same(before)) {
          return false;
        }
      }
      return true;
    }

    ResolvedWindowRule m_rule;
    std::vector<ResolvedWindowRule> m_history;
    WindowRuleState m_state;
    RuleIdentity m_identity;
    bool m_namesSettled = false;
    bool m_contentTypeSettled = false;
  };

} // namespace andromeda
