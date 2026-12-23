#include "countdown/countdown.h"

#include "core/log.h"
#include "i18n/i18n.h"
#include "util/string_utils.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <ctime>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <nlohmann/json.hpp>
#include <ranges>
#include <utility>

namespace {

  constexpr Logger kLog("countdown");

  // A wall clock that moved less than this against the boot clock drifted; nobody set it.
  constexpr std::chrono::milliseconds kWallDrift{2000};

  std::chrono::milliseconds read(clockid_t id) {
    timespec t{};
    ::clock_gettime(id, &t);
    return std::chrono::seconds(t.tv_sec) + std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::nanoseconds(t.tv_nsec));
  }

  bool isDigit(char c) { return c >= '0' && c <= '9'; }
  bool isLetter(char c) { return std::isalpha(static_cast<unsigned char>(c)) != 0; }

  // Reads a typed time from the front of a text.
  class Reader {
  public:
    explicit Reader(std::string_view text) : m_text(text) {}

    void spaces() {
      while (!m_text.empty() && m_text.front() == ' ') {
        m_text.remove_prefix(1);
      }
    }

    // "10", "1.5" or "1,5".
    std::optional<double> number() {
      std::size_t n = 0;
      double value = 0.0;
      while (n < m_text.size() && isDigit(m_text[n])) {
        value = value * 10.0 + (m_text[n++] - '0');
      }
      if (n == 0 || n > 6) {
        return std::nullopt;
      }
      if (n + 1 < m_text.size() && (m_text[n] == '.' || m_text[n] == ',') && isDigit(m_text[n + 1])) {
        double place = 0.1;
        for (++n; n < m_text.size() && isDigit(m_text[n]); ++n, place /= 10.0) {
          value += (m_text[n] - '0') * place;
        }
      }
      m_text.remove_prefix(n);
      return value;
    }

    // The letters up to the next space, digit or sign, folded.
    [[nodiscard]] std::string word() const {
      const auto end = std::ranges::find_if_not(m_text, isLetter);
      return StringUtils::toLower(std::string(m_text.begin(), end));
    }

    void skip(std::size_t n) { m_text.remove_prefix(n); }
    [[nodiscard]] std::string_view rest() const noexcept { return m_text; }
    // The word or number just read ended: a space or the end follows.
    [[nodiscard]] bool atBreak() const noexcept { return m_text.empty() || m_text.front() == ' '; }

  private:
    std::string_view m_text;
  };

  // Seconds in a unit; 0 for no unit. `alone` is false for the letters that mean another unit in other places.
  struct Unit {
    std::string_view word;
    double seconds;
    bool alone;
  };
  constexpr auto kUnits = std::to_array<Unit>({
      {"h", 3600.0, true},  {"hr", 3600.0, true},   {"hrs", 3600.0, true},   {"hour", 3600.0, true}, {"hours", 3600.0, true},
      {"min", 60.0, true},  {"mins", 60.0, true},   {"minute", 60.0, true},  {"minutes", 60.0, true}, {"m", 60.0, false},
      {"sec", 1.0, true},   {"secs", 1.0, true},    {"second", 1.0, true},   {"seconds", 1.0, true},  {"s", 1.0, false},
  });

  const Unit* unitOf(std::string_view word) {
    const auto it = std::ranges::find(kUnits, word, &Unit::word);
    return it == kUnits.end() ? nullptr : &*it;
  }

  struct Length {
    double seconds = 0.0;
    bool plain = false; // it has a unit that means only a time
    std::string_view rest;
  };

  std::optional<Length> readLength(std::string_view text) {
    Reader reader(text);
    reader.spaces();
    Length out;
    double last = std::numeric_limits<double>::infinity(); // the unit before: each next one is smaller
    while (true) {
      const Reader before = reader;
      reader.spaces();
      const auto value = reader.number();
      if (!value.has_value()) {
        reader = before;
        break;
      }
      if (!reader.rest().empty() && reader.rest().front() == ':' && std::isinf(last)) {
        // "1:30" is minutes and seconds, "1:20:00" has hours.
        std::vector<double> parts{*value};
        while (!reader.rest().empty() && reader.rest().front() == ':' && parts.size() < 3) {
          reader.skip(1);
          const auto part = reader.number();
          if (!part.has_value() || *part >= 60.0) {
            return std::nullopt;
          }
          parts.push_back(*part);
        }
        if (!reader.atBreak()) {
          return std::nullopt;
        }
        for (const double part : parts) {
          out.seconds = out.seconds * 60.0 + part;
        }
        last = 0.0;
        break;
      }
      Reader unitAt = reader;
      unitAt.spaces();
      const std::string word = unitAt.word();
      if (const Unit* unit = unitOf(word); unit != nullptr && unit->seconds < last) {
        unitAt.skip(word.size());
        reader = unitAt;
        out.seconds += *value * unit->seconds;
        out.plain = out.plain || unit->alone;
        last = unit->seconds;
        if (last <= 1.0) {
          break;
        }
        continue;
      }
      // No unit: minutes at the start and after hours, seconds after minutes. "10x" and "1h 20 %" are no time.
      Reader after = reader;
      after.spaces();
      const bool seconds = last <= 60.0;
      if (!reader.atBreak() || (seconds && !after.rest().empty())) {
        reader = before; // "10 min 2 eggs" is ten minutes
        break;
      }
      out.seconds += *value * (seconds ? 1.0 : 60.0);
      last = 0.0;
      break;
    }
    if (std::isinf(last) || !reader.atBreak()) {
      return std::nullopt;
    }
    out.rest = reader.rest();
    return out;
  }

  // Cuts `name` at a whole UTF-8 character.
  std::string shortName(std::string_view name) {
    std::string out(StringUtils::trim(name));
    std::ranges::replace_if(out, [](unsigned char c) { return c < 0x20 || c == 0x7f; }, ' ');
    std::size_t characters = 0;
    for (std::size_t i = 0; i < out.size(); ++i) {
      if ((static_cast<unsigned char>(out[i]) & 0xC0U) != 0x80U && characters++ == countdown::kLongestName) {
        out.resize(i);
        break;
      }
    }
    return out;
  }

} // namespace

namespace countdown {

  Clock Clock::now() { return {.boot = read(CLOCK_BOOTTIME), .wall = read(CLOCK_REALTIME)}; }

  milliseconds left(const Item& item, const Clock& now) {
    switch (item.state) {
    case State::Running:
      return std::max(item.end.boot - now.boot, milliseconds::zero());
    case State::Paused:
      return item.left;
    case State::Done:
      break;
    }
    return milliseconds::zero();
  }

  milliseconds late(const Item& item, const Clock& now) {
    return item.state == State::Done ? std::max(now.boot - item.end.boot, milliseconds::zero()) : milliseconds::zero();
  }

  Item* List::item(std::uint32_t id) {
    const auto it = std::ranges::find(m_items, id, &Item::id);
    return it == m_items.end() ? nullptr : &*it;
  }

  const Item* List::find(std::uint32_t id) const {
    const auto it = std::ranges::find(m_items, id, &Item::id);
    return it == m_items.end() ? nullptr : &*it;
  }

  bool List::has(State state) const { return std::ranges::contains(m_items, state, &Item::state); }

  std::optional<std::uint32_t> List::start(milliseconds total, std::string_view name, const Clock& now) {
    if (total < kShortest || total > kLongest || m_items.size() >= kMostAtOnce) {
      return std::nullopt;
    }
    m_items.push_back({
        .id = m_nextId++,
        .name = shortName(name),
        .total = total,
        .end = {.boot = now.boot + total, .wall = now.wall + total},
    });
    return m_items.back().id;
  }

  bool List::pause(std::uint32_t id, const Clock& now) {
    Item* timer = item(id);
    if (timer == nullptr || timer->state != State::Running || timer->end.boot <= now.boot) {
      return false; // one that is over rings; it does not pause
    }
    timer->left = countdown::left(*timer, now);
    timer->state = State::Paused;
    return true;
  }

  bool List::resume(std::uint32_t id, const Clock& now) {
    Item* timer = item(id);
    if (timer == nullptr || timer->state != State::Paused) {
      return false;
    }
    timer->state = State::Running;
    timer->end = {.boot = now.boot + timer->left, .wall = now.wall + timer->left};
    return true;
  }

  bool List::add(std::uint32_t id, milliseconds more, const Clock& now) {
    Item* timer = item(id);
    if (timer == nullptr || more <= milliseconds::zero()) {
      return false;
    }
    const milliseconds next = countdown::left(*timer, now) + more;
    if (next > kLongest) {
      return false;
    }
    if (timer->state == State::Done) {
      timer->total = more;
      timer->state = State::Running;
    } else {
      timer->total += more;
    }
    if (timer->state == State::Paused) {
      timer->left = next;
    } else {
      timer->end = {.boot = now.boot + next, .wall = now.wall + next};
    }
    return true;
  }

  bool List::stop(std::uint32_t id) {
    return std::erase_if(m_items, [id](const Item& timer) { return timer.id == id; }) > 0;
  }

  std::vector<std::uint32_t> List::expire(const Clock& now) {
    std::vector<const Item*> ended;
    for (Item& timer : m_items) {
      if (timer.state == State::Running && timer.end.boot <= now.boot) {
        timer.state = State::Done;
        ended.push_back(&timer);
      }
    }
    std::ranges::stable_sort(ended, {}, [](const Item* timer) { return timer->end.boot; });
    return ended | std::views::transform(&Item::id) | std::ranges::to<std::vector>();
  }

  bool List::followWallClock(const Clock& now) {
    bool moved = false;
    for (Item& timer : m_items) {
      const milliseconds wall = now.wall + (timer.end.boot - now.boot);
      if (timer.state != State::Paused && std::chrono::abs(wall - timer.end.wall) > kWallDrift) {
        timer.end.wall = wall;
        moved = true;
      }
    }
    return moved;
  }

  std::vector<Item> List::sorted() const {
    std::vector<Item> out = m_items;
    const auto rank = [](const Item& timer) {
      const int group = timer.state == State::Done ? 0 : timer.state == State::Running ? 1 : 2;
      return std::pair(group, timer.state == State::Paused ? timer.left : timer.end.boot);
    };
    std::ranges::stable_sort(out, {}, rank);
    return out;
  }

  std::optional<milliseconds> List::nextEnd() const {
    std::optional<milliseconds> next;
    for (const Item& timer : m_items) {
      if (timer.state == State::Running && (!next.has_value() || timer.end.boot < *next)) {
        next = timer.end.boot;
      }
    }
    return next;
  }

  std::string List::store(std::string_view bootId) const {
    if (m_items.empty()) {
      return {};
    }
    auto timers = nlohmann::json::array();
    for (const Item& timer : m_items) {
      nlohmann::json entry{{"id", timer.id}, {"total", timer.total.count()}};
      if (!timer.name.empty()) {
        entry["name"] = timer.name;
      }
      if (timer.state == State::Paused) {
        entry["left"] = timer.left.count();
      } else {
        entry["end_boot"] = timer.end.boot.count();
        entry["end"] = timer.end.wall.count();
        entry["done"] = timer.state == State::Done;
      }
      timers.push_back(std::move(entry));
    }
    return nlohmann::json{{"boot", bootId}, {"timers", std::move(timers)}}.dump(
        -1, ' ', false, nlohmann::json::error_handler_t::replace
    );
  }

  List List::restore(std::string_view stored, std::string_view bootId, const Clock& now) {
    List list;
    if (stored.empty()) {
      return list;
    }
    try {
      const auto root = nlohmann::json::parse(stored);
      const bool sameBoot = !bootId.empty() && root.at("boot").get<std::string>() == bootId;
      for (const auto& entry : root.at("timers")) {
        Item timer{
            .id = entry.at("id").get<std::uint32_t>(),
            .name = shortName(entry.value("name", std::string{})),
            .total = std::clamp(milliseconds(entry.at("total").get<std::int64_t>()), kShortest, kLongest * 2),
        };
        if (entry.contains("left")) {
          timer.state = State::Paused;
          timer.left = std::clamp(milliseconds(entry.at("left").get<std::int64_t>()), kShortest, kLongest);
        } else {
          timer.state = entry.at("done").get<bool>() ? State::Done : State::Running;
          timer.end.wall = milliseconds(entry.at("end").get<std::int64_t>());
          timer.end.boot = sameBoot ? milliseconds(entry.at("end_boot").get<std::int64_t>())
                                    : now.boot + (timer.end.wall - now.wall);
          // A computer that lost its time of day starts years back: nothing has more left than it was set for.
          if (timer.end.boot - now.boot > timer.total) {
            timer.end = {.boot = now.boot + timer.total, .wall = now.wall + timer.total};
          }
        }
        if (list.m_items.size() < kMostAtOnce && list.find(timer.id) == nullptr) {
          list.m_nextId = std::max(list.m_nextId, timer.id + 1);
          list.m_items.push_back(std::move(timer));
        }
      }
    } catch (const nlohmann::json::exception& error) {
      kLog.warn("saved timers are unreadable: {}", error.what());
      return {};
    }
    return list;
  }

  std::string bootId() {
    std::ifstream file("/proc/sys/kernel/random/boot_id");
    std::string id;
    std::getline(file, id);
    return id;
  }

  std::optional<Typed> typed(std::string_view text, std::string_view word) {
    // The word may stand on either side of the time: "timer 10 tea", "5 minute timer for tea".
    std::string kept;
    bool named = false;
    const std::string folded = StringUtils::foldForSearch(word);
    for (const auto& part : std::views::split(text, ' ')) {
      const std::string_view piece(part);
      if (piece.empty()) {
        continue;
      }
      const std::string plain = StringUtils::foldForSearch(piece);
      if (!named && (plain == "timer" || plain == folded)) {
        named = true;
        continue;
      }
      kept.append(kept.empty() ? "" : " ").append(piece);
    }
    Reader reader(kept);
    if (named) {
      for (std::string first = reader.word(); first == "set" || first == "start" || first == "a" || first == "for";
           first = reader.word()) {
        reader.skip(first.size());
        reader.spaces();
      }
    }
    auto length = readLength(reader.rest());
    std::string before;
    if (named) {
      // "tea timer 10": the name comes first.
      const std::string_view all = reader.rest();
      for (std::size_t at = all.find(' '); !length.has_value() && at != std::string_view::npos; at = all.find(' ', at + 1)) {
        length = readLength(all.substr(at + 1));
        if (length.has_value() && !length->rest.empty()) {
          length.reset();
        }
        before = length.has_value() ? all.substr(0, at) : std::string_view{};
      }
    }
    if (!length.has_value() || (!named && !length->plain)) {
      return std::nullopt;
    }
    Reader name(length->rest);
    name.spaces();
    if (name.word() == "for") {
      name.skip(3);
      name.spaces();
    }
    if (!named && !name.rest().empty()) {
      // "2 hours in minutes" and "1 h + 20 min" are sums.
      constexpr auto kSums = std::to_array<std::string_view>({"in", "to", "as", "per", "of", "at", "plus", "minus"});
      if (static_cast<unsigned char>(name.rest().front()) < 0x80 && !isLetter(name.rest().front())) {
        return std::nullopt;
      }
      if (std::ranges::contains(kSums, name.word())) {
        return std::nullopt;
      }
    }
    const milliseconds total(std::llround(length->seconds * 1000.0));
    if (total < kShortest || total > kLongest) {
      return std::nullopt;
    }
    return Typed{.total = total, .name = shortName(before.empty() ? name.rest() : before), .named = named};
  }

  bool asksForTimers(std::string_view text, std::string_view word) {
    const std::string query = StringUtils::foldForSearch(StringUtils::trim(text));
    return query.size() >= 3
        && (std::string_view("timers").starts_with(query) || StringUtils::foldForSearch(word).starts_with(query));
  }

  std::string clockText(milliseconds left) {
    const std::int64_t seconds = std::chrono::ceil<std::chrono::seconds>(std::max(left, milliseconds::zero())).count();
    return seconds < 3600 ? std::format("{}:{:02}", seconds / 60, seconds % 60)
                          : std::format("{} {:02}", i18n::tr("time.units.hour-compact", "count", seconds / 3600), seconds / 60 % 60);
  }

  std::string lengthText(milliseconds length) {
    const std::int64_t seconds = std::chrono::ceil<std::chrono::seconds>(length).count();
    std::string out;
    const auto add = [&out](const char* key, std::int64_t count) {
      if (count > 0) {
        const std::string part = i18n::trp(key, static_cast<long>(count));
        out = out.empty() ? part : i18n::tr("time.duration.two-parts", "first", out, "second", part);
      }
    };
    add("time.units.hour", seconds / 3600);
    add("time.units.minute", seconds / 60 % 60);
    add("time.units.second", seconds % 60);
    return out;
  }

} // namespace countdown
