#include "core/json_text.h"

#include "check.h"

ANDROMEDA_TEST(textThatIsNotUtf8StaysInTheAnswer) {
  CHECK_EQ(andromeda::jsonText({{"err", "plain"}}), R"({"err":"plain"})");
  CHECK_EQ(andromeda::jsonText({{"title", "\xC9"
                                          "cran"}}),
           "{\"title\":\"\xEF\xBF\xBD"
           "cran\"}");
  // Names apps choose are keys too, in the saved window places.
  nlohmann::json names = nlohmann::json::object();
  names["\xC9"] = 1;
  CHECK_EQ(andromeda::jsonText(names), "{\"\xEF\xBF\xBD\":1}");
  CHECK_EQ(andromeda::jsonText({{"a", 1}}, 2), "{\n  \"a\": 1\n}");
}

int main() { return RUN_TESTS(); }
