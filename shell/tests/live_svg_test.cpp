// The reader of animated SVGs: what moves becomes a part, what cannot move stands still, and no file breaks it.
#include "render/live/live_svg.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <fstream>
#include <iterator>
#include <print>
#include <random>
#include <string>

namespace {

  constexpr const char* kSpin =
      R"x(<animateTransform attributeName="transform" type="rotate" from="0 50 50" to="360 50 50" dur="8s" repeatCount="indefinite"/>)x";

  std::string svg(const std::string& inside, const std::string& attributes = R"x(viewBox="0 0 100 100")x") {
    return std::format(R"x(<svg xmlns="http://www.w3.org/2000/svg" {}>{}</svg>)x", attributes, inside);
  }

  std::shared_ptr<const live::Scene> read(const std::string& text, int size = 100) {
    auto scene = live::readSvg(text, size, size);
    return scene.has_value() ? *scene : nullptr;
  }

  // The pixel of a picture part at a point of the drawing.
  std::array<int, 4> pixel(const live::Part& part, float x, float y) {
    const auto px = static_cast<int>((x - part.bounds.x0) / (part.bounds.x1 - part.bounds.x0) * static_cast<float>(part.width));
    const auto py = static_cast<int>((y - part.bounds.y0) / (part.bounds.y1 - part.bounds.y0) * static_cast<float>(part.height));
    if (px < 0 || py < 0 || px >= part.width || py >= part.height) {
      return {};
    }
    const std::uint8_t* p = &part.pixels[(static_cast<std::size_t>(py) * static_cast<std::size_t>(part.width) + static_cast<std::size_t>(px)) * 4];
    return {p[0], p[1], p[2], p[3]};
  }

  bool near(float a, float b, float by = 0.01F) { return std::abs(a - b) <= by; }

} // namespace

TEST_MAIN(live_svg) {
  // Nothing moves, nothing to play.
  TEST_CHECK(read(svg(R"x(<rect width="100" height="100" fill="red"/>)x")) == nullptr);
  TEST_CHECK(read(svg(std::format(R"x(<defs><g>{}</g></defs><rect width="9" height="9"/>)x", kSpin))) == nullptr);

  // Steady, moving, steady: three parts in order; the middle one turns.
  {
    const auto scene = read(svg(std::format(
        R"x(<rect width="100" height="100" fill="#ff0000"/><rect x="40" y="0" width="20" height="20" fill="#00ff00">{}</rect><rect x="45" y="45" width="10" height="10" fill="#0000ff"/>)x",
        kSpin
    )));
    TEST_CHECK(scene != nullptr && scene->parts.size() == 3);
    TEST_CHECK(scene->parts[0].opaque && !scene->parts[0].moves());
    TEST_CHECK((pixel(scene->parts[0], 50, 10) == std::array{255, 0, 0, 255}));
    TEST_CHECK(scene->parts[1].moves() && scene->parts[1].width < 40);
    TEST_CHECK((pixel(scene->parts[1], 50, 10) == std::array{0, 255, 0, 255}));
    TEST_CHECK((pixel(scene->parts[2], 50, 50) == std::array{0, 0, 255, 255}));
    const Vec2 p = scene->parts[1].transform(2.0).transformPoint(50, 10); // a quarter turn
    TEST_CHECK(near(p.x, 90) && near(p.y, 50));
    // 40 units from the middle at 45 degrees a second.
    TEST_CHECK(scene->speed(0.0, {0, 0, 100, 100}, 1.0F) > 25.0F && scene->speed(0.0, {0, 0, 100, 100}, 1.0F) < 45.0F);
    TEST_CHECK(scene->speed(0.0, {0, 60, 100, 100}, 1.0F) == 0.0F); // not where anyone looks
    TEST_CHECK(scene->movingBounds(0.0)->y1 < 25.0F);
  }

  // The groups around a moving part place it, and their transform is not applied twice.
  {
    const auto scene = read(svg(
        std::format(
            R"x(<g transform="translate(20 0)"><g transform="scale(2)"><path d="M0 0H5V5H0Z" fill="#fff" transform="translate(9 9)">{}</path></g></g>)x",
            R"x(<animateTransform attributeName="transform" type="translate" values="0 0;10 0;0 0" dur="4s" repeatCount="indefinite"/>)x"
        ),
        R"x(viewBox="10 0 100 100")x"
    ));
    TEST_CHECK(scene != nullptr && scene->parts.size() == 1);
    const live::Part& part = scene->parts[0];
    TEST_CHECK((pixel(part, 2, 2) == std::array{255, 255, 255, 255}));
    const Vec2 start = part.transform(0.0).transformPoint(0, 0); // the animation takes the place of the attribute
    TEST_CHECK(near(start.x, 10) && near(start.y, 0));
    const Vec2 half = part.transform(1.0).transformPoint(0, 0);
    TEST_CHECK(near(half.x, 20));
  }

  // additive="sum" keeps the attribute, a late start keeps the resting place, and motions of groups add up.
  {
    const auto scene = read(svg(
        R"x(<g><animateTransform attributeName="transform" type="translate" from="0 0" to="0 10" dur="10s" repeatCount="indefinite"/>)x"
        R"x(<circle r="4" fill="#fff" transform="translate(30 30)"><animateTransform attributeName="transform" additive="sum" type="rotate" from="0" to="360" begin="5s" dur="4s" repeatCount="indefinite"/></circle>)x"
        R"x(<circle r="4" cx="5" cy="5" fill="#fff"/></g>)x"
    ));
    TEST_CHECK(scene != nullptr && scene->parts.size() == 2);
    const Vec2 p = scene->parts[0].transform(5.0).transformPoint(0, 0);
    TEST_CHECK(near(p.x, 30) && near(p.y, 35));
    const Vec2 q = scene->parts[0].transform(6.0).transformPoint(1, 0);
    TEST_CHECK(near(q.x, 30) && near(q.y, 37));
    TEST_CHECK(near(scene->parts[1].transform(5.0).transformPoint(0, 0).y, 5));
  }

  // Lines, circles and ellipses without a fill hold no picture, and inherit their paint.
  {
    const auto scene = read(svg(std::format(
        R"x(<g fill="none" stroke="#80ff00" stroke-width="2"><circle cx="50" cy="50" r="30">{0}</circle><g opacity=".5"><ellipse cx="50" cy="50" rx="30" ry="9"/></g></g><g stroke="#fff"><line x1="1" x2="9"/>{0}</g>)x",
        kSpin
    )));
    TEST_CHECK(scene != nullptr && scene->parts.size() == 3);
    TEST_CHECK(scene->parts[0].pixels.empty() && scene->parts[0].lines.size() > 50);
    TEST_CHECK((scene->parts[0].lines[0].color == std::array<std::uint8_t, 4>{128, 255, 0, 255}));
    TEST_CHECK(near(std::hypot(scene->parts[0].lines[0].nx, scene->parts[0].lines[0].ny), 1.0F));
    TEST_CHECK(near(scene->parts[0].bounds.x0, 19) && near(scene->parts[0].bounds.x1, 81));
    TEST_CHECK(!scene->parts[1].moves() && !scene->parts[1].pixels.empty());
    TEST_CHECK(!scene->parts[2].pixels.empty() || !scene->parts[2].lines.empty());
  }

  // A fade, with an easing.
  {
    const auto scene = read(svg(
        R"x(<rect width="10" height="10" opacity=".2" fill="#fff"><animate attributeName="opacity" values="0;1;0" keyTimes="0;.5;1" calcMode="spline" keySplines=".4 0 .6 1;.4 0 .6 1" dur="2s" repeatCount="indefinite"/></rect>)x"
    ));
    TEST_CHECK(scene != nullptr && scene->parts.size() == 1);
    TEST_CHECK((pixel(scene->parts[0], 5, 5) == std::array{255, 255, 255, 255}));
    TEST_CHECK(near(scene->parts[0].alpha(0.5), 0.5F) && near(scene->parts[0].alpha(1.0), 1.0F));
    TEST_CHECK(scene->parts[0].alpha(0.1) < 0.1F);
  }

  // What cannot be taken apart, does not repeat, or is no transform stands still.
  for (const char* still :
       {R"x(<g opacity=".5"><rect width="9" height="9">%</rect></g>)x", R"x(<g clip-path="url(#a)"><rect width="9" height="9">%</rect></g>)x",
        R"x(<rect width="9" height="9"><animate attributeName="x" to="9" dur="1s" repeatCount="indefinite"/></rect>)x",
        R"x(<rect width="9" height="9"><animateTransform attributeName="transform" type="rotate" to="9" dur="1s"/></rect>)x",
        R"x(<rect width="9" height="9"><animateTransform attributeName="transform" type="rotate" to="9" dur="0s" repeatCount="indefinite"/></rect>)x"}) {
    std::string text = still;
    if (const auto at = text.find('%'); at != std::string::npos) {
      text.replace(at, 1, kSpin);
    }
    TEST_CHECK(read(svg(text)) == nullptr);
  }

  // A large part is kept only as far as it can be seen, and never past the budget.
  {
    const auto scene = read(
        svg(R"x(<rect x="-5000" y="-5000" width="10000" height="10000" fill="#fff"><animateTransform attributeName="transform" type="translate" from="0 0" to="20 0" dur="9s" repeatCount="indefinite"/></rect>)x"),
        1000
    );
    TEST_CHECK(scene != nullptr && scene->parts.size() == 1);
    TEST_CHECK(scene->bytes() < std::size_t{4} * 4 * 1000 * 1000);
    TEST_CHECK(scene->parts[0].bounds.x1 > 100.0F && scene->parts[0].bounds.x1 < 200.0F);
  }

  // Files that are no SVG, or try to be more.
  for (const char* bad :
       {"", "<", "<svg", "<svg>", "<svg></g></svg>", "<svg><g></svg></g>", "text", "<svg a=1></svg>", "<svg a='></svg>",
        R"x(<!DOCTYPE svg [<!ENTITY a "aaaa">]><svg viewBox="0 0 1 1"/>)x", "<html/>", "<svg/><svg/>",
        R"x(<svg viewBox="0 0 0 0"/>)x", R"x(<svg viewBox="0 0 nan 1"/>)x"}) {
    TEST_CHECK(read(bad) == nullptr);
  }
  std::string deep;
  for (int i = 0; i < 5000; ++i) {
    deep += "<g>";
  }
  TEST_CHECK(read(svg(deep + kSpin)) == nullptr);

  // Small files that would take gigabytes of lines, or a second for each frame.
  {
    const auto refused = [](const std::string& text) {
      const auto scene = live::readSvg(text, 1000, 1000);
      return !scene.has_value();
    };
    std::string rings;
    for (int i = 0; i < 20000; ++i) {
      rings += R"x(<circle r="4000"/>)x";
    }
    TEST_CHECK(refused(svg(std::format(R"x(<g fill="none" stroke="#fff">{}{}</g>)x", kSpin, rings))));
    std::string spins;
    for (int i = 0; i < 2000; ++i) {
      spins += R"x(<animateTransform attributeName="transform" type="rotate" by="9" dur="9s" repeatCount="indefinite" additive="sum"/>)x";
    }
    std::string dots;
    for (int i = 0; i < 100; ++i) {
      dots += std::format(R"x(<g>{}<circle r="9"/></g>)x", kSpin);
    }
    TEST_CHECK(refused(svg(std::format(R"x(<g fill="none" stroke="#fff">{}{}</g>)x", spins, dots))));
  }

  // Broken in a thousand places: any answer will do but a crash.
  const std::string whole = svg(std::format(
      R"x(<style>.a{{fill:red}}</style><g transform="translate(5 5) rotate(3)">{0}<circle r="9" fill="none" stroke="#fff">{0}</circle><path class="a" d="M0 0L9 9H1Z"/></g><use href="#x"/>)x",
      kSpin
  ));
  std::mt19937 dice(7); // NOLINT: the same files on every run
  for (int round = 0; round < 1500; ++round) {
    std::string text = whole;
    for (int cut = 0; cut < 1 + round % 4; ++cut) {
      const std::size_t at = dice() % text.size();
      switch (dice() % 4) {
      case 0:
        text.erase(at, 1 + dice() % 12);
        break;
      case 1:
        text[at] = static_cast<char>(dice() % 256);
        break;
      case 2:
        text.insert(at, text.substr(dice() % text.size(), dice() % 40));
        break;
      default:
        text.insert(at, std::to_string(static_cast<long>(dice()) - 2000000000L));
        break;
      }
      if (text.empty()) {
        break;
      }
    }
    (void)read(text, 64);
  }

  // LIVE_SVG=<file> reads one more, for a look at what it costs.
  if (const char* path = std::getenv("LIVE_SVG"); path != nullptr) {
    const auto scene = live::readSvgFile(path, 2560, 1600);
    TEST_CHECK(scene.has_value() && *scene != nullptr);
    std::size_t lines = 0;
    std::size_t pixels = 0;
    for (const auto& part : (*scene)->parts) {
      lines += part.lines.size();
      pixels += part.pixels.size();
    }
    std::println("{} parts, {} MB of pictures, {} line points", (*scene)->parts.size(), pixels >> 20U, lines);
  }
  return 0;
}
