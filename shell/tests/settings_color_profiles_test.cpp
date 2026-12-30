#include "shell/settings/settings_color_profiles.h"
#include "tests/test_main.h"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <print>
#include <string>
#include <string_view>
#include <unistd.h>

namespace {

  namespace fs = std::filesystem;
  using settings::ColorProfileProblem;

  int g_failures = 0;

  void expectTrue(const char* what, bool cond) {
    if (!cond) {
      std::println(stderr, "settings_color_profiles_test: FAIL: {}", what);
      ++g_failures;
    }
  }

  std::string be32(std::uint32_t value) {
    std::string out;
    for (int shift = 24; shift >= 0; shift -= 8) {
      out += static_cast<char>(value >> static_cast<unsigned>(shift) & 0xFFU);
    }
    return out;
  }

  // A header and one 'desc' tag.
  std::string profile(std::string_view kind, std::string_view space, const std::string& description) {
    std::string data(128, '\0');
    data.replace(12, 4, kind);
    data.replace(16, 4, space);
    data.replace(36, 4, "acsp");
    data += be32(1) + "desc" + be32(144) + be32(static_cast<std::uint32_t>(description.size())) + description;
    return data;
  }

  std::string plainText(std::string_view text) {
    return "desc" + be32(0) + be32(static_cast<std::uint32_t>(text.size() + 1)) + std::string(text) + '\0';
  }

  // Version 4: German first, English second.
  std::string languages(std::u16string_view german, std::u16string_view english) {
    const auto utf16 = [](std::u16string_view text) {
      std::string out;
      for (const char16_t unit : text) {
        out += static_cast<char>(unit >> 8U);
        out += static_cast<char>(unit & 0xFFU);
      }
      return out;
    };
    const std::string de = utf16(german);
    const std::string en = utf16(english);
    const auto size = [](const std::string& text) { return be32(static_cast<std::uint32_t>(text.size())); };
    return "mluc"
        + be32(0)
        + be32(2)
        + be32(12)
        + "deDE"
        + size(de)
        + be32(40)
        + "enUS"
        + size(en)
        + be32(static_cast<std::uint32_t>(40 + de.size()))
        + de
        + en;
  }

  void write(const fs::path& path, std::string_view data) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary).write(data.data(), static_cast<std::streamsize>(data.size()));
  }

} // namespace

TEST_MAIN(settings_color_profiles) {
  const fs::path root = fs::temp_directory_path() / ("settings-color-profiles-" + std::to_string(getpid()));
  const fs::path own = root / "own";
  const fs::path shared = root / "shared";
  const std::string meter = profile("mntr", "RGB ", plainText("ThinkPad X1 measured"));
  write(own / "meter.icc", meter);
  write(shared / "sub" / "dell.ICM", profile("mntr", "RGB ", languages(u"Dell Bildschirm", u"Dell ☀ \U0001F5A5 P3")));
  write(shared / "nameless.icc", profile("mntr", "RGB ", plainText("")));
  write(shared / "space.icc", profile("spac", "RGB ", plainText("Adobe RGB")));
  write(shared / "printer.icc", profile("prtr", "CMYK", plainText("Printer")));
  write(shared / "text.icc", "not a profile");
  write(shared / "other.txt", meter);

  const auto found = settings::findColorProfiles(std::array{own, shared, root / "missing"});
  expectTrue("three screen profiles", found.size() == 3);
  if (found.size() == 3) {
    expectTrue("own first", found[0].name == "ThinkPad X1 measured");
    expectTrue("English, beyond the basic plane", found[1].name == "Dell ☀ 🖥 P3");
    expectTrue("the file's name when it has none", found[2].name == "nameless");
  }

  // Offsets and sizes that lead outside the file.
  std::string broken = profile("mntr", "RGB ", plainText("Broken"));
  broken.replace(136, 4, be32(0xFFFFFFF0U));
  write(root / "broken.icc", broken);
  expectTrue("a tag outside the file", settings::colorProfileName(root / "broken.icc") == "broken");
  std::string longCount = profile("mntr", "RGB ", languages(u"a", u"b"));
  longCount.replace(152, 4, be32(0xFFFFFFFFU));
  write(root / "count.icc", longCount);
  expectTrue("more languages than there are", settings::colorProfileName(root / "count.icc") == "b");
  write(root / "short.icc", meter.substr(0, 100));
  expectTrue("a cut file", !settings::colorProfileName(root / "short.icc"));

  write(root / "downloads" / "space.icc", profile("spac", "RGB ", plainText("Adobe RGB")));
  const fs::path added = root / "new" / "icc";
  expectTrue("a working space can be added", settings::addColorProfile(shared / "space.icc", added).has_value());
  const auto first = settings::addColorProfile(own / "meter.icc", added);
  expectTrue("copied", first == added / "meter.icc" && fs::exists(added / "meter.icc"));
  expectTrue("not copied twice", settings::addColorProfile(own / "meter.icc", added) == added / "meter.icc");
  expectTrue("already there", settings::addColorProfile(added / "meter.icc", added) == added / "meter.icc");
  write(root / "second" / "meter.icc", profile("mntr", "RGB ", plainText("ThinkPad X1 measured")) + "more");
  const auto second = settings::addColorProfile(root / "second" / "meter.icc", added);
  expectTrue("another file of that name is kept beside it", second == added / "meter 2.icc");
  const auto twins = settings::findColorProfiles(std::array{added});
  expectTrue("twins are told apart", twins.size() == 2 && twins[0].name == "ThinkPad X1 measured (meter 2.icc)");
  const auto refused = settings::addColorProfile(shared / "text.icc", added);
  expectTrue("refused", !refused && refused.error() == ColorProfileProblem::NotAProfile);
  write(root / "file", "x");
  const auto unsaved = settings::addColorProfile(own / "meter.icc", root / "file" / "icc");
  expectTrue("not saved", !unsaved && unsaved.error() == ColorProfileProblem::NotSaved);

  fs::remove_all(root);
  return g_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
