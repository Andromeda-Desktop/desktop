#include "capture/screen_text.h"

#include "util/string_utils.h"

#include <algorithm>
#include <cmath>
#include <span>
#include <tuple>
#include <utility>

namespace capture {
  namespace {

    using picture_text::Box;
    using picture_text::End;
    using picture_text::Line;

    template <class... F> struct Overload : F... {
      using F::operator()...;
    };

    bool intersects(const LogicalRect& a, const LogicalRect& b) {
      return a.x < b.x + b.width && b.x < a.x + a.width && a.y < b.y + b.height && b.y < a.y + a.height;
    }

    bool touchesScreen(const LogicalRect& screen, const TextTarget& target) {
      return std::visit(
          Overload{
              [&](const LogicalRect& frame) { return intersects(screen, frame); },
              [&](capture_selection::Point point) { return capture_selection::contains(screen, point); },
          },
          target
      );
    }

  } // namespace

  ScreenText::ScreenText(picture_text::Client& client, Hooks hooks) : m_client(client), m_hooks(std::move(hooks)) {}

  ScreenText::~ScreenText() { stop(); }

  // ---- places ----

  Box ScreenText::pixels(const Source& source, const LogicalRect& area) {
    const float sx = static_cast<float>(source.width) / static_cast<float>(source.logical.width);
    const float sy = static_cast<float>(source.height) / static_cast<float>(source.logical.height);
    const auto left = static_cast<float>(area.x - source.logical.x);
    const auto top = static_cast<float>(area.y - source.logical.y);
    return {
        .left = left * sx,
        .top = top * sy,
        .right = (left + static_cast<float>(area.width)) * sx,
        .bottom = (top + static_cast<float>(area.height)) * sy,
    };
  }

  picture_text::Point ScreenText::pixel(const Source& source, capture_selection::Point point) {
    const Box box = pixels(source, {.x = static_cast<int>(point.x), .y = static_cast<int>(point.y), .width = 1, .height = 1});
    return {(box.left + box.right) * 0.5F, (box.top + box.bottom) * 0.5F};
  }

  // The lines that must be read before the target can be copied.
  std::vector<const Line*> ScreenText::wanted(const Source& source, const TextTarget& target) {
    std::vector<const Line*> lines;
    const auto add = [&](auto wants) {
      for (const Line& line : source.lines) {
        if (wants(line)) {
          lines.push_back(&line);
        }
      }
    };
    std::visit(
        Overload{
            [&](const LogicalRect& frame) {
              add([box = pixels(source, frame)](const Line& l) { return picture_text::touches(l.quad, box); });
            },
            [&](capture_selection::Point point) {
              if (const auto block = picture_text::blockAt(source.lines, pixel(source, point))) {
                add([block](const Line& l) { return l.block == *block; });
              }
            },
        },
        target
    );
    return lines;
  }

  std::string ScreenText::text(const Source& source, const TextTarget& target, bool keepBreaks) {
    if (const auto* frame = std::get_if<LogicalRect>(&target)) {
      return picture_text::joined(picture_text::within(source.lines, pixels(source, *frame)), keepBreaks);
    }
    std::vector<Line> block;
    for (const Line* line : wanted(source, target)) {
      block.push_back(*line);
    }
    return picture_text::joined(block, keepBreaks);
  }

  bool ScreenText::complete(const Source& source, const TextTarget& target) {
    return std::ranges::all_of(wanted(source, target), [](const Line* line) { return line->read; });
  }

  // Only a line that nothing could be read from can be of a script that is missing.
  bool ScreenText::unreadable(const Source& source, const TextTarget& target) {
    return std::ranges::any_of(wanted(source, target), [](const Line* line) { return line->read && line->text.empty(); });
  }

  // ---- state ----

  std::vector<ScreenText::Source>* ScreenText::sources() {
    return const_cast<std::vector<Source>*>(std::as_const(*this).sources());
  }

  const std::vector<ScreenText::Source>* ScreenText::sources() const {
    return std::visit(
        Overload{
            [](const Idle&) -> const std::vector<Source>* { return nullptr; },
            [](const auto& phase) -> const std::vector<Source>* { return &phase.sources; },
        },
        m_phase
    );
  }

  ScreenText::Source* ScreenText::source(std::uint64_t run, const std::string& output) {
    std::vector<Source>* all = run == m_run ? sources() : nullptr;
    if (all == nullptr) {
      return nullptr;
    }
    const auto found = std::ranges::find(*all, output, &Source::output);
    return found == all->end() ? nullptr : &*found;
  }

  std::optional<TextTarget> ScreenText::target() const {
    return std::visit(
        Overload{
            [](const Idle&) -> std::optional<TextTarget> { return std::nullopt; },
            [](const Following& following) -> std::optional<TextTarget> {
              return following.frame ? std::optional<TextTarget>(*following.frame) : std::nullopt;
            },
            [](const auto& phase) -> std::optional<TextTarget> { return phase.target; },
        },
        m_phase
    );
  }

  void ScreenText::start(std::vector<capture_selection::Screen> screens) {
    stop();
    const std::uint64_t run = m_run;
    // Several screens are read from left to right.
    std::ranges::sort(screens, {}, [](const capture_selection::Screen& s) { return std::tuple(s.logical.x, s.logical.y); });
    Following following;
    for (const capture_selection::Screen& screen : screens) {
      following.sources.push_back({.output = screen.output, .logical = screen.logical});
    }
    m_phase = std::move(following);
    for (const capture_selection::Screen& screen : screens) {
      m_hooks.pixels(
          screen.output,
          [this, alive = std::weak_ptr(m_alive), run, output = screen.output](std::optional<ScreencopyImage> image) {
            if (!alive.expired() && run == m_run) {
              grabbed(output, std::move(image));
            }
          }
      );
      if (run != m_run) {
        return;
      }
    }
  }

  void ScreenText::grabbed(const std::string& output, std::optional<ScreencopyImage> image) {
    Source* at = source(m_run, output);
    if (at == nullptr || !std::holds_alternative<Grabbing>(at->progress)) {
      return;
    }
    if (image && image->width > 0 && image->height > 0) {
      at->progress = Queued{std::move(*image)};
    } else {
      at->progress = Ended{.end = End::Failed};
    }
    startReads();
    advance();
  }

  void ScreenText::startReads() {
    std::vector<Source>* all = sources();
    if (all == nullptr) {
      return;
    }
    auto running = static_cast<std::size_t>(std::ranges::count_if(*all, [](const Source& s) {
      return std::holds_alternative<Reading>(s.progress) || std::holds_alternative<Closing>(s.progress);
    }));
    for (Source& at : *all) {
      const auto* queued = std::get_if<Queued>(&at.progress);
      if (queued == nullptr || running >= kMostReads) {
        continue;
      }
      const ScreencopyImage& image = queued->image;
      at.width = image.width;
      at.height = image.height;
      const auto on = [this, run = m_run, output = at.output](auto then) {
        if (Source* found = source(run, output)) {
          then(*found);
        }
      };
      const ReadId read = m_client.read(
          {
              .pixels = image.rgba,
              .width = static_cast<std::uint32_t>(image.width),
              .height = static_cast<std::uint32_t>(image.height),
              .stride = static_cast<std::uint32_t>(image.width) * 4U,
              .format = picture_text::PixelFormat::Rgba,
          },
          {},
          {
              .lines =
                  [this, on](const std::vector<Line>& lines) {
                    on([&](Source& s) {
                      s.lines = lines;
                      if (auto* reading = std::get_if<Reading>(&s.progress)) {
                        reading->found = true;
                      }
                      if (const auto wants = target()) {
                        focus(s, *wants);
                      }
                      advance();
                    });
                  },
              .ended =
                  [this, on](End how, const std::vector<std::string>& missing) {
                    on([&](Source& s) { ended(s, how, missing); });
                  },
          }
      );
      at.progress = Reading{.read = read};
      ++running;
    }
  }

  void ScreenText::ended(Source& source, End how, std::vector<std::string> missing) {
    // A read that was told to finish had everything that is wanted.
    const End end = std::holds_alternative<Closing>(source.progress) ? End::Done : how;
    source.progress = Ended{.end = end, .missing = std::move(missing)};
    startReads();
    advance();
  }

  // Tells the service only what it does not know: a frame moves with every motion of the pointer.
  void ScreenText::focus(Source& source, const TextTarget& target) {
    auto* reading = std::get_if<Reading>(&source.progress);
    if (reading == nullptr || !reading->found) {
      return;
    }
    std::vector<std::uint32_t> unread;
    Box around;
    for (const Line* line : wanted(source, target)) {
      if (line->read) {
        continue;
      }
      const auto [left, right] = std::ranges::minmax(line->quad, {}, &picture_text::Point::x);
      const auto [top, bottom] = std::ranges::minmax(line->quad, {}, &picture_text::Point::y);
      around = unread.empty() ? Box{left.x, top.y, right.x, bottom.y}
                              : Box{std::min(around.left, left.x), std::min(around.top, top.y),
                                    std::max(around.right, right.x), std::max(around.bottom, bottom.y)};
      unread.push_back(line->number);
    }
    // What was read since the last focus() left the list; only another line needs a new one.
    if (std::ranges::includes(reading->focus, unread)) {
      return;
    }
    if (const auto* frame = std::get_if<LogicalRect>(&target)) {
      around = pixels(source, *frame);
    }
    reading->focus = std::move(unread);
    const float left = std::max(0.0F, std::floor(around.left));
    const float top = std::max(0.0F, std::floor(around.top));
    m_client.focus(
        reading->read,
        {
            .x = static_cast<std::int32_t>(left),
            .y = static_cast<std::int32_t>(top),
            .width = static_cast<std::uint32_t>(std::max(1.0F, std::ceil(around.right) - left)),
            .height = static_cast<std::uint32_t>(std::max(1.0F, std::ceil(around.bottom) - top)),
        }
    );
  }

  void ScreenText::follow(const std::optional<LogicalRect>& frame) {
    auto* following = std::get_if<Following>(&m_phase);
    if (following == nullptr) {
      return;
    }
    following->frame = frame;
    if (frame) {
      for (Source& at : following->sources) {
        focus(at, *frame);
      }
    }
  }

  bool ScreenText::hasText(capture_selection::Point point) const {
    const auto* following = std::get_if<Following>(&m_phase);
    if (following == nullptr) {
      return false;
    }
    const auto at = std::ranges::find_if(following->sources, [point](const Source& s) {
      return capture_selection::contains(s.logical, point);
    });
    if (at == following->sources.end()) {
      return false;
    }
    const auto here = [&] { return picture_text::blockAt(at->lines, pixel(*at, point)).has_value(); };
    return std::visit(
        Overload{
            [&](const Reading& reading) { return !reading.found || here(); },
            [&](const Ended& end) { return end.end != End::Done || here(); },
            [](const auto&) { return true; },
        },
        at->progress
    );
  }

  void ScreenText::copy(const TextTarget& target) {
    auto* following = std::get_if<Following>(&m_phase);
    if (following == nullptr) {
      return;
    }
    std::vector<Source> needed;
    for (Source& at : following->sources) {
      if (touchesScreen(at.logical, target)) {
        needed.push_back(std::move(at));
      } else {
        release(at);
      }
    }
    m_phase = Taking{.sources = std::move(needed), .target = target};
    startReads();
    for (Source& at : *sources()) {
      focus(at, target);
    }
    advance();
  }

  // Goes on as far as what is known allows, and tells what came of it.
  void ScreenText::advance() {
    if (auto* taking = std::get_if<Taking>(&m_phase)) {
      if (std::ranges::any_of(taking->sources, [](const Source& s) {
            return std::holds_alternative<Grabbing>(s.progress);
          })) {
        return;
      }
      Finishing next{.sources = std::move(taking->sources), .target = taking->target};
      m_phase = std::move(next);
      const std::uint64_t run = m_run;
      m_hooks.letGo();
      if (run != m_run) {
        return;
      }
    }
    auto* finishing = std::get_if<Finishing>(&m_phase);
    if (finishing == nullptr) {
      if (std::holds_alternative<Following>(m_phase)) {
        m_hooks.changed();
      }
      return;
    }
    for (Source& at : finishing->sources) {
      const auto* reading = std::get_if<Reading>(&at.progress);
      if (reading == nullptr || !reading->found || !complete(at, finishing->target)) {
        continue;
      }
      if (unreadable(at, finishing->target)) {
        const ReadId read = reading->read;
        at.progress = Closing{read};
        m_client.finish(read);
      } else {
        release(at);
        at.progress = Ended{};
      }
    }
    startReads();
    if (std::ranges::all_of(finishing->sources, [](const Source& s) { return std::holds_alternative<Ended>(s.progress); })) {
      const Finishing done = std::move(*finishing);
      m_phase = Idle{};
      ++m_run;
      deliver(done);
    }
  }

  void ScreenText::deliver(const Finishing& finishing) {
    PictureTextRead result;
    for (const Source& at : finishing.sources) {
      const Ended& end = std::get<Ended>(at.progress);
      if (end.end != End::Done && (at.lines.empty() || !complete(at, finishing.target))) {
        // Half of the text would look like all of it.
        m_hooks.copied({.end = end.end == End::Stopped ? End::Failed : end.end, .text = {}, .missing = {}});
        return;
      }
      const std::string read = text(at, finishing.target, m_hooks.keepBreaks());
      if (!StringUtils::isBlank(read)) {
        result.text += (result.text.empty() ? "" : "\n\n") + read;
      }
      if (unreadable(at, finishing.target)) {
        for (const std::string& model : end.missing) {
          if (!std::ranges::contains(result.missing, model)) {
            result.missing.push_back(model);
          }
        }
      }
    }
    m_hooks.copied(std::move(result));
  }

  void ScreenText::release(Source& source) {
    if (const auto* reading = std::get_if<Reading>(&source.progress)) {
      m_client.stop(reading->read);
    } else if (const auto* closing = std::get_if<Closing>(&source.progress)) {
      m_client.stop(closing->read);
    }
  }

  void ScreenText::stillGone() {
    if (std::holds_alternative<Following>(m_phase) || std::holds_alternative<Taking>(m_phase)) {
      stop();
    }
  }

  void ScreenText::stop() {
    ++m_run;
    Phase before = std::exchange(m_phase, Idle{});
    std::visit(
        Overload{
            [](Idle&) {},
            [this](auto& phase) {
              for (Source& at : phase.sources) {
                release(at);
              }
            },
        },
        before
    );
  }

  // ---- what the overlay shows ----

  std::vector<picture_text::Quad> ScreenText::marks(const std::string& output, const LogicalRect& frame) const {
    std::vector<picture_text::Quad> quads;
    const std::vector<Source>* all = sources();
    if (all == nullptr) {
      return quads;
    }
    const auto at = std::ranges::find(*all, output, &Source::output);
    if (at == all->end() || at->lines.empty() || !intersects(at->logical, frame)) {
      return quads;
    }
    const Box box = pixels(*at, frame);
    for (const Line& line : at->lines) {
      if (!picture_text::touches(line.quad, box)) {
        continue;
      }
      if (line.read) {
        for (const Line& part : picture_text::within(std::span(&line, 1), box)) {
          quads.push_back(part.quad);
        }
      } else if (const auto part = picture_text::cut(line.quad, box)) {
        quads.push_back(*part);
      }
    }
    const float sx = static_cast<float>(at->logical.width) / static_cast<float>(at->width);
    const float sy = static_cast<float>(at->logical.height) / static_cast<float>(at->height);
    for (picture_text::Quad& quad : quads) {
      for (picture_text::Point& point : quad) {
        point = {point.x * sx, point.y * sy};
      }
    }
    return quads;
  }

  ScreenText::Summary ScreenText::summary(const LogicalRect& frame) const {
    Summary summary;
    const std::vector<Source>* all = sources();
    if (all == nullptr) {
      return summary;
    }
    for (const Source& at : *all) {
      if (!intersects(at.logical, frame)) {
        continue;
      }
      summary.lines += picture_text::rows(marks(at.output, frame));
      const bool looking = std::visit(
          Overload{
              [](const Grabbing&) { return true; },
              [](const Queued&) { return true; },
              [](const Reading& reading) { return !reading.found; },
              [](const Closing&) { return false; },
              [](const Ended&) { return false; },
          },
          at.progress
      );
      summary.looking = summary.looking || looking;
    }
    return summary;
  }

} // namespace capture
