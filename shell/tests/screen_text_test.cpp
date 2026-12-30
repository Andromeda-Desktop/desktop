// Model test of copying text from the held screens: seeded random orders of pixels, places, lines, ends, frames, clicks,
// cancels and new starts, against a reader whose true text is known.
//
// Invariants: one answer to each copy(), none after a cancel or a new start; an answer holds the whole text of its
// target; the screens are let go once, when no pixels of the target are outstanding, and before the answer; at most
// kMostReads pictures are with the reader, none once the answer is there; whatever the order, the answer comes.
#include "capture/screen_text.h"
#include "fake_picture_text_client.h"
#include "tests/test_main.h"

#include <algorithm>
#include <functional>
#include <iterator>
#include <map>
#include <print>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <vector>

using capture::ScreenText;
using capture::TextTarget;
using capture_selection::Point;
using picture_text::End;
using picture_text::Line;

namespace {

  int g_failures = 0;
  std::string g_where;

  void check(bool ok, const std::string& what) {
    if (!ok) {
      ++g_failures;
      if (g_failures <= 20) {
        std::println(stderr, "FAIL {}: {}", g_where, what);
      }
    }
  }

  constexpr int kScreens = 6;
  constexpr int kWidth = 100;
  constexpr int kHeight = 60;
  constexpr int kLines = 5;

  // Screens in a row, every other one with two pixels for each logical one.
  int scaleOf(int screen) { return 1 + (screen % 2); }
  LogicalRect logicalOf(int screen) { return {.x = screen * kWidth, .y = 0, .width = kWidth, .height = kHeight}; }

  picture_text::Quad quadOf(int x, int y, int width, int scale) {
    const auto at = [scale](int px, int py) {
      return picture_text::Point{static_cast<float>(px * scale), static_cast<float>(py * scale)};
    };
    return {at(x, y), at(x + width, y), at(x + width, y + 6), at(x, y + 6)};
  }

  // Two words on each line, two lines in each block; nothing can be read from the third line of the odd screens.
  std::vector<Line> truthOf(int screen) {
    std::vector<Line> lines;
    const int scale = scaleOf(screen);
    for (int i = 0; i < kLines; ++i) {
      const int y = 2 + i * 12;
      Line line{.number = static_cast<std::uint32_t>(i), .block = static_cast<std::uint32_t>(i / 2),
                .quad = quadOf(10, y, 80, scale), .text = {}, .words = {}, .confidence = 1.0, .read = true};
      if (screen % 2 == 0 || i != 2) {
        const std::string name = std::to_string(screen) + std::to_string(i);
        line.text = "a" + name + " b" + name;
        line.words = {{.start = 0, .end = 3, .quad = quadOf(10, y, 30, scale)},
                      {.start = 4, .end = 7, .quad = quadOf(60, y, 30, scale)}};
      }
      lines.push_back(std::move(line));
    }
    return lines;
  }

  struct Expected {
    std::string text;
    bool unreadable = false;
  };

  Expected expected(const TextTarget& target) {
    Expected out;
    const auto add = [&out](const std::string& text) {
      if (!text.empty()) {
        out.text += (out.text.empty() ? "" : "\n\n") + text;
      }
    };
    for (int screen = 0; screen < kScreens; ++screen) {
      const LogicalRect logical = logicalOf(screen);
      const auto scale = static_cast<float>(scaleOf(screen));
      const std::vector<Line> lines = truthOf(screen);
      if (const auto* frame = std::get_if<LogicalRect>(&target)) {
        const picture_text::Box box{
            .left = static_cast<float>(frame->x - logical.x) * scale,
            .top = static_cast<float>(frame->y - logical.y) * scale,
            .right = static_cast<float>(frame->x + frame->width - logical.x) * scale,
            .bottom = static_cast<float>(frame->y + frame->height - logical.y) * scale,
        };
        add(picture_text::joined(picture_text::within(lines, box), true));
        for (const Line& line : lines) {
          out.unreadable = out.unreadable || (line.text.empty() && picture_text::touches(line.quad, box));
        }
        continue;
      }
      const Point point = std::get<Point>(target);
      if (!capture_selection::contains(logical, point)) {
        continue;
      }
      const auto block = picture_text::blockAt(
          lines, {(static_cast<float>(point.x - logical.x) + 0.5F) * scale, (static_cast<float>(point.y) + 0.5F) * scale}
      );
      std::vector<Line> taken;
      std::ranges::copy_if(lines, std::back_inserter(taken), [&](const Line& l) { return block && l.block == *block; });
      add(picture_text::joined(taken, true));
      out.unreadable = std::ranges::any_of(taken, [](const Line& l) { return l.text.empty(); });
    }
    return out;
  }

  // Reads as the service does, one step at a time and in any order.
  class Reader final : public picture_text::Client {
  public:
    struct Job {
      int screen = 0;
      picture_text::Reading reading;
      std::vector<Line> lines;
      bool found = false;
      bool finishing = false;
    };
    std::map<ReadId, Job> jobs;
    std::size_t most = 0;

    ReadId read(const picture_text::Picture& picture, const std::vector<std::string>&, picture_text::Reading r) override {
      const int screen = picture.pixels.front();
      check(picture.width == static_cast<std::uint32_t>(kWidth * scaleOf(screen)), "a picture of another size");
      jobs.emplace(++m_last, Job{.screen = screen, .reading = std::move(r), .lines = {}});
      most = std::max(most, jobs.size());
      return m_last;
    }
    void focus(ReadId id, const picture_text::Area& area) override {
      check(jobs.contains(id), "focus of a read that is over");
      check(area.width > 0 && area.height > 0 && area.x >= 0 && area.y >= 0, "focus on nothing");
    }
    void stop(ReadId id) override { check(jobs.erase(id) == 1, "stop of a read that is over"); }
    void finish(ReadId id) override {
      const auto job = jobs.find(id);
      check(job != jobs.end() && !job->second.finishing, "finish of a read that is over");
      if (job != jobs.end()) {
        job->second.finishing = true;
      }
    }
    void models(picture_text::Models) override {}
    void download(const std::string&, std::function<void(std::optional<Error>)>) override {}
    void remove(const std::string&, std::function<void(std::optional<Error>)>) override {}
    void setModelListener(picture_text::ModelChanged) override {}

    void step(ReadId id, int line) {
      Job& job = jobs.at(id);
      if (job.finishing) {
        end(id, End::Stopped);
        return;
      }
      const std::vector<Line> truth = truthOf(job.screen);
      if (!job.found) {
        job.found = true;
        for (const Line& l : truth) {
          job.lines.push_back({.number = l.number, .block = l.block, .quad = l.quad, .text = {}, .words = {}});
        }
      } else {
        const auto unread = std::ranges::find_if(job.lines, [line](const Line& l) {
          return !l.read && l.number >= static_cast<std::uint32_t>(line);
        });
        if (unread == job.lines.end()) {
          if (std::ranges::all_of(job.lines, &Line::read)) {
            end(id, End::Done);
          }
          return;
        }
        *unread = truth[unread->number];
      }
      const auto call = job.reading.lines;
      call(std::vector(job.lines));
    }

    void end(ReadId id, End how) {
      auto job = jobs.extract(id);
      job.mapped().reading.ended(how, {"cyrillic"});
    }

  private:
    ReadId m_last = 0;
  };

  class Dice {
  public:
    explicit Dice(unsigned seed) : m_rng(seed) {}
    int range(int low, int high) { return std::uniform_int_distribution<int>(low, high)(m_rng); }
    bool chance(int percent) { return range(1, 100) <= percent; }
    LogicalRect frame() {
      const int x = range(0, kScreens * kWidth - 5);
      const int y = range(0, kHeight - 5);
      const int wide = chance(15) ? kScreens * kWidth : 150;
      return {.x = x, .y = y, .width = std::min(range(2, wide), kScreens * kWidth - x),
              .height = std::min(range(2, kHeight), kHeight - y)};
    }
    Point point() {
      const int x = range(0, kScreens * kWidth - 1);
      return {static_cast<double>(x), static_cast<double>(range(0, kHeight - 1))};
    }

  private:
    std::mt19937 m_rng;
  };

  struct World {
    Reader reader;
    struct Grab {
      int screen = 0;
      std::function<void(std::optional<ScreencopyImage>)> done;
    };
    std::vector<Grab> grabs;
    // Pixels that a run asked for and did not wait for.
    std::vector<Grab> late;
    // What copy() asked for and has no answer yet.
    std::optional<TextTarget> asked;
    bool letGo = false;
    bool broken = false; // a picture or a read of this start() failed
    bool stillGoesWithIt = false;
    int answers = 0;
    std::set<End> ends;
    std::size_t scripts = 0;
    ScreenText text{
        reader,
        {
            .pixels =
                [this](const std::string& output, auto done) { grabs.push_back({std::stoi(output), std::move(done)}); },
            .changed = [] {},
            .letGo =
                [this] {
                  check(asked.has_value() && !letGo, "let go without a copy, or twice");
                  letGo = true;
                  for (const Grab& grab : grabs) {
                    check(!asked || !touches(grab.screen), "let go before the pixels are here");
                  }
                  // As the capture session does.
                  leaveGrabs();
                  text.stillGone();
                },
            .copied = [this](PictureTextRead read) { copied(read); },
            .keepBreaks = [] { return true; },
        }
    };

    bool touches(int screen) const {
      const LogicalRect s = logicalOf(screen);
      if (const auto* frame = std::get_if<LogicalRect>(&*asked)) {
        return frame->x < s.x + s.width && s.x < frame->x + frame->width;
      }
      return capture_selection::contains(s, std::get<Point>(*asked));
    }

    void copied(const PictureTextRead& read) {
      check(asked.has_value(), "copied what nobody asked for");
      check(letGo, "copied before the screens were let go");
      check(reader.jobs.empty(), "a read goes on after the answer");
      if (!asked) {
        return;
      }
      const Expected truth = expected(*asked);
      ends.insert(read.end);
      if (read.end == End::Done) {
        check(read.text == truth.text, "wrong text: '" + read.text + "' for '" + truth.text + "'");
        check(read.missing.empty() || truth.unreadable, "a script is missed that no line needs");
        scripts += read.missing.size();
        if (truth.unreadable && !broken) {
          check(read.missing == std::vector<std::string>{"cyrillic"}, "a missing script is not told");
        }
      } else {
        check(broken, "failed without a failure");
        check(read.text.empty(), "half a text");
      }
      ++answers;
      asked.reset();
    }

    void leaveGrabs() {
      std::ranges::move(grabs, std::back_inserter(late));
      grabs.clear();
    }

    void start() {
      leaveGrabs();
      asked.reset();
      letGo = false;
      broken = false;
      std::vector<capture_selection::Screen> screens;
      for (const int screen : {3, 0, 5, 1, 4, 2}) {
        screens.push_back({.output = std::to_string(screen), .logical = logicalOf(screen)});
      }
      text.start(std::move(screens));
    }

    void grab(std::size_t index, bool ok) {
      const Grab grab = std::move(grabs[index]);
      grabs.erase(grabs.begin() + static_cast<std::ptrdiff_t>(index));
      if (!ok) {
        broken = true;
        grab.done(std::nullopt);
        return;
      }
      const int scale = scaleOf(grab.screen);
      ScreencopyImage image{.width = kWidth * scale, .height = kHeight * scale};
      image.rgba.assign(static_cast<std::size_t>(image.width * image.height) * 4, static_cast<std::uint8_t>(grab.screen));
      grab.done(std::move(image));
    }

    void step(Dice& dice) {
      auto job = reader.jobs.begin();
      std::advance(job, dice.range(0, static_cast<int>(reader.jobs.size()) - 1));
      reader.step(job->first, dice.range(0, kLines - 1));
    }
  };

  void testModel() {
    int answers = 0;
    std::size_t scripts = 0;
    std::size_t most = 0;
    std::set<End> ends;
    for (unsigned seed = 1; seed <= 3000 && g_failures == 0; ++seed) {
      Dice dice(seed);
      World world;
      world.start();
      for (int i = 0; i < 80 && g_failures == 0; ++i) {
        g_where = "seed " + std::to_string(seed) + " step " + std::to_string(i);
        const int before = world.answers;
        if (!world.late.empty() && dice.chance(20)) {
          const World::Grab grab = std::move(world.late.back());
          world.late.pop_back();
          grab.done(std::nullopt);
        }
        const int what = dice.range(0, 99);
        if (what < 20 && !world.grabs.empty()) {
          world.grab(static_cast<std::size_t>(dice.range(0, static_cast<int>(world.grabs.size()) - 1)), dice.chance(97));
        } else if (what < 70 && !world.reader.jobs.empty()) {
          world.step(dice);
        } else if (what < 85) {
          world.text.follow(dice.chance(90) ? std::optional(dice.frame()) : std::nullopt);
        } else if (what < 91) {
          if (!world.asked && !world.letGo) {
            const TextTarget target = dice.chance(75) ? TextTarget{dice.frame()} : TextTarget{dice.point()};
            const auto* point = std::get_if<Point>(&target);
            if (point == nullptr || world.text.hasText(*point)) {
              world.asked = target;
              world.text.copy(target);
            } else {
              check(expected(target).text.empty() && !expected(target).unreadable, "a click on text does nothing");
            }
          }
        } else if (what < 93 && !world.reader.jobs.empty()) {
          world.broken = true;
          world.reader.end(world.reader.jobs.begin()->first, End::Failed);
        } else if (what < 95) {
          world.asked.reset();
          world.letGo = true;
          world.leaveGrabs();
          world.text.stop();
          check(world.reader.jobs.empty(), "a read goes on after a cancel");
          world.start();
        } else if (what < 97) {
          world.start();
        } else if (!world.letGo) {
          // The still is gone on its own: a screen was removed.
          world.asked.reset();
          world.letGo = true;
          world.leaveGrabs();
          world.text.stillGone();
          check(world.reader.jobs.empty(), "a read goes on without its screens");
          world.start();
        }
        check(world.answers - before <= 1, "two answers at once");
        check(world.reader.jobs.size() <= ScreenText::kMostReads, "more pictures than the service takes");
      }
      // Whatever is still open comes to its end.
      g_where = "seed " + std::to_string(seed) + " end";
      for (int i = 0; i < 2000 && world.asked && g_failures == 0; ++i) {
        if (!world.grabs.empty()) {
          world.grab(0, true);
        } else if (!world.reader.jobs.empty()) {
          world.step(dice);
        } else {
          break;
        }
      }
      check(!world.asked, "no answer");
      answers += world.answers;
      scripts += world.scripts;
      most = std::max(most, world.reader.most);
      ends.merge(world.ends);
    }
    if (g_failures == 0) {
      g_where = "coverage";
      check(answers > 1000, "too few answers");
      check(scripts > 0, "a missing script was never told");
      check(most == ScreenText::kMostReads, "the reader was never full");
      check(ends == std::set<End>{End::Done, End::Failed}, "an end was never reached");
    }
  }

  void testMarks() {
    g_where = "marks";
    World world;
    world.start();
    const LogicalRect frame{.x = 100, .y = 0, .width = 50, .height = 20};
    check(world.text.summary(frame).looking && world.text.marks("1", frame).empty(), "marks before the pixels");
    const auto at = std::ranges::find(world.grabs, 1, &World::Grab::screen);
    world.grab(static_cast<std::size_t>(at - world.grabs.begin()), true);
    const auto job = world.reader.jobs.begin()->first;
    world.reader.step(job, 0);
    // The places are known, no letter is read: both lines are cut at the frame, in logical pixels.
    auto marks = world.text.marks("1", frame);
    check(marks.size() == 2 && marks[0] == quadOf(10, 2, 40, 1), "an unread line is not cut to the frame");
    check(world.text.summary(frame) == ScreenText::Summary{.lines = 2, .looking = false}, "wrong count");
    world.reader.step(job, 0);
    marks = world.text.marks("1", frame);
    check(marks.size() == 2 && marks[0] == quadOf(10, 2, 30, 1), "a line that is read is not cut to its words");
    check(world.text.marks("0", frame).empty(), "marks on another screen");
    check(!world.text.hasText({105, 5}) && world.text.hasText({115, 5}), "a click beside the text finds it");
  }

  // What the frame needs is waited for, nothing else.
  void testWaitsForTheFrameOnly() {
    g_where = "only the frame";
    World world;
    world.start();
    while (!world.grabs.empty()) {
      world.grab(0, true);
    }
    const LogicalRect frame{.x = 0, .y = 0, .width = 100, .height = 10};
    world.asked = frame;
    world.text.copy(frame);
    check(world.letGo && world.reader.jobs.size() == 1, "other screens are still read");
    const auto job = world.reader.jobs.begin()->first;
    world.reader.step(job, 0);
    check(world.answers == 0, "answered before the line was read");
    world.reader.step(job, 0);
    check(world.answers == 1, "waits for lines outside the frame");
  }

} // namespace

TEST_MAIN(screen_text) {
  testMarks();
  testWaitsForTheFrameOnly();
  testModel();
  if (g_failures != 0) {
    std::println(stderr, "{} failures", g_failures);
  }
  return g_failures == 0 ? 0 : 1;
}
