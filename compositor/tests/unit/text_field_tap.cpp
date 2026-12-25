#include "input/text_field_tap.h"

#include "check.h"

#include <optional>

using andromeda::TextFieldTap;
using Field = TextFieldTap::Field;

namespace {

  const int kApp = 0;
  const int kOther = 0;
  const std::optional<Field> kNoField;

  // The app's caret, 16 px high at y 100.
  Field caret(const void* client = &kApp) { return {.client = client, .top = 100.0, .height = 16.0}; }

} // namespace

ANDROMEDA_TEST(aFieldThatAnswersATapIsReportedOnce) {
  TextFieldTap tap;
  tap.down(&kApp, 0, 50, 105, 1000);
  CHECK(!tap.up(0, 1080, kNoField));
  CHECK(tap.changed(1120, caret()));
  CHECK(!tap.changed(1130, caret()));
}

ANDROMEDA_TEST(aFieldThatAnswersBeforeTheFingerLiftsIsReportedAtTheLift) {
  TextFieldTap tap;
  tap.down(&kApp, 0, 50, 105, 1000);
  CHECK(!tap.changed(1010, caret()));
  CHECK(tap.up(0, 1080, caret()));
  CHECK(!tap.changed(1090, caret()));
}

ANDROMEDA_TEST(aTapThatNoFieldAnswersIsNotReported) {
  TextFieldTap tap;
  tap.down(&kApp, 0, 50, 105, 1000);
  // The field is active, and the tap was on a button beside it.
  CHECK(!tap.up(0, 1080, caret()));
  CHECK(!tap.changed(1080 + TextFieldTap::kAnswerMs + 1, caret()));
}

ANDROMEDA_TEST(scrollingHoldingAndTwoFingersAreNoTap) {
  TextFieldTap tap;
  tap.down(&kApp, 0, 50, 105, 1000);
  tap.motion(0, 50, 105 + TextFieldTap::kSlop + 1);
  CHECK(!tap.up(0, 1080, caret()));
  CHECK(!tap.changed(1090, caret()));

  tap.down(&kApp, 0, 50, 105, 2000);
  CHECK(!tap.up(0, 2000 + TextFieldTap::kHoldMs + 1, caret()));
  CHECK(!tap.changed(2000 + TextFieldTap::kHoldMs + 2, caret()));

  tap.down(&kApp, 0, 50, 105, 4000);
  tap.down(&kApp, 1, 90, 105, 4010);
  CHECK(!tap.up(0, 4050, caret()));
  CHECK(!tap.up(1, 4060, caret()));
  CHECK(!tap.changed(4070, caret()));
}

ANDROMEDA_TEST(aSmallShakeIsStillATap) {
  TextFieldTap tap;
  tap.down(&kApp, 0, 50, 105, 1000);
  tap.motion(0, 54, 109);
  CHECK(!tap.up(0, 1080, kNoField));
  CHECK(tap.changed(1090, caret()));
}

ANDROMEDA_TEST(typingWithoutATapIsNotReported) {
  TextFieldTap tap;
  CHECK(!tap.changed(1000, caret()));
  tap.down(&kApp, 0, 50, 105, 2000);
  tap.cancel();
  CHECK(!tap.up(0, 2050, caret()));
  CHECK(!tap.changed(2060, caret()));
}

ANDROMEDA_TEST(anotherClientsFieldDoesNotAnswer) {
  TextFieldTap tap;
  tap.down(&kOther, 0, 50, 105, 1000);
  CHECK(!tap.up(0, 1080, kNoField));
  CHECK(!tap.changed(1090, caret()));
}

ANDROMEDA_TEST(aTapThatOnlyBringsAWindowToTheFrontIsNotReported) {
  TextFieldTap tap;
  tap.down(&kApp, 0, 50, 400, 1000);
  tap.focusMoved();
  // The window's field had the caret before: it enables again because the window has the focus.
  CHECK(!tap.changed(1010, caret()));
  CHECK(!tap.up(0, 1080, caret()));
  CHECK(!tap.changed(1100, caret()));

  // The same with the finger on the field, and with a client that does not say where its caret is.
  tap.down(&kApp, 0, 50, 105, 2000);
  tap.focusMoved();
  CHECK(!tap.changed(2010, caret()));
  CHECK(tap.up(0, 2080, caret()));
  tap.down(&kApp, 0, 50, 400, 3000);
  tap.focusMoved();
  CHECK(!tap.up(0, 3080, kNoField));
  CHECK(tap.changed(3100, Field{.client = &kApp}));
}

int main() { return RUN_TESTS(); }
