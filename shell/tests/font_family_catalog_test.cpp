#include "widgets/font_family_catalog.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <string>
#include <vector>

TEST_MAIN(font_family_catalog) {
  TEST_CHECK(
      settings::parseFontFamilyList("JetBrainsMono Nerd Font\n") == std::vector<std::string>{"JetBrainsMono Nerd Font"}
  );
  TEST_CHECK((
      settings::parseFontFamilyList("FUNK\\-JIVE\n7\\-Segment\n") == std::vector<std::string>{"7-Segment", "FUNK-JIVE"}
  ));
  TEST_CHECK((settings::parseFontFamilyList("Foo\\, Bar,Baz\n") == std::vector<std::string>{"Baz", "Foo, Bar"}));
  return 0;
}
