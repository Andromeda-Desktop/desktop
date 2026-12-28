#include "view/opening_rules.h"

#include "check.h"
#include "view/alone_effect.h"
#include "view/opening_inset.h"

using andromeda::AloneEffect;
using andromeda::ContentType;
using andromeda::CurrentRules;
using andromeda::OpeningInset;
using andromeda::OpeningRules;
using andromeda::ResolvedWindowRule;
using andromeda::RuleIdentityRef;

ANDROMEDA_TEST(anOpeningValueAppliesOnceEvenWhenItGoesAwayAndComesBack) {
  ResolvedWindowRule floats;
  floats.defaultFloating = true;
  OpeningRules opening;
  opening.open({}, {}, {});
  CHECK(opening.unseen(floats, &ResolvedWindowRule::defaultFloating));
  CHECK(!opening.unseen({}, &ResolvedWindowRule::defaultFloating));
  opening.choose(floats);
  opening.choose({});
  CHECK(!opening.unseen(floats, &ResolvedWindowRule::defaultFloating));
}

ANDROMEDA_TEST(aFractionCountsAsSeenOnlyWhereNoPixelsHidIt) {
  constexpr auto px = &ResolvedWindowRule::defaultFloatingWidthPx;
  constexpr auto fraction = &ResolvedWindowRule::defaultFloatingWidth;
  ResolvedWindowRule both;
  both.defaultFloatingWidthPx = 640;
  both.defaultFloatingWidth = 0.5;
  ResolvedWindowRule half;
  half.defaultFloatingWidth = 0.5;
  OpeningRules opening;
  opening.open(both, {}, {});
  CHECK(!opening.unseenExtent(both, px, fraction));
  CHECK(opening.unseenExtent(half, px, fraction));
  opening.choose(half);
  CHECK(!opening.unseenExtent(half, px, fraction));
}

ANDROMEDA_TEST(aLateNameChangesOnlyTheNames) {
  OpeningRules opening;
  opening.open({}, {.appId = "app", .title = {}, .xdgTag = "tag", .contentType = ContentType::None}, {});
  opening.awaitLate(true, true);
  CHECK(!opening.namesSettled() && !opening.contentTypeSettled());
  opening.settleNames("app", "");
  CHECK(opening.namesSettled() && !opening.contentTypeSettled());
  CHECK(opening.identity().title == "" && opening.identity().xdgTag == "tag");
}

ANDROMEDA_TEST(currentRulesTellAnAbsentTitleFromAnEmptyOne) {
  const RuleIdentityRef absent{.appId = "app", .title = {}, .xdgTag = {}, .contentType = ContentType::None};
  RuleIdentityRef empty = absent;
  empty.title = "";
  CurrentRules rules;
  rules.store({}, 3, {}, absent);
  CHECK(rules.find(3, {}, absent) != nullptr);
  CHECK(rules.find(3, {}, empty) == nullptr);
  CHECK(rules.find(4, {}, absent) == nullptr);
  rules.invalidate();
  CHECK(rules.find(3, {}, absent) == nullptr);
}

ANDROMEDA_TEST(anUndoneAloneEffectKeepsWhatWasTried) {
  ResolvedWindowRule wide;
  wide.defaultScrollingExtent = 1.0;
  AloneEffect alone;
  alone.appliedWidth(0.5);
  alone.setTried(wide);
  CHECK(alone.active() && alone.widthBefore() == 0.5);
  alone.undone();
  CHECK(!alone.active() && !alone.widthBefore());
  CHECK(alone.triedLast(wide));
  alone.forgetTried();
  CHECK(!alone.triedLast(wide));
}

ANDROMEDA_TEST(anOpeningPictureGoesFromItsStartToItsPlace) {
  constexpr wlr_box rest{100, 100, 400, 200};
  const auto same = [](const wlr_box& a, const wlr_box& b) {
    return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
  };
  OpeningInset inset;
  CHECK(!inset.active());
  inset.setScale(0.5);
  inset.setSlide(10);
  CHECK(inset.active());
  CHECK(same(inset.startFor(rest), {200, 160, 200, 100}));
  CHECK(same(inset.boxAt(rest, 0.0), inset.startFor(rest)));
  CHECK(same(inset.boxAt(rest, 1.2), rest));
  inset.setFrom(wlr_box{0, 0, 40, 40});
  CHECK(same(inset.boxAt(rest, 0.0), {0, 0, 40, 40}));
  CHECK(same(inset.boxAt(rest, 1.0), rest));
  CHECK(inset.boxAt(rest, 1.2).width > rest.width);
  inset.clear();
  CHECK(!inset.active());
}

int main() { return RUN_TESTS(); }
