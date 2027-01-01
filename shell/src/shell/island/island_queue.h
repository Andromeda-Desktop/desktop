#pragma once

#include <algorithm>
#include <cstdint>
#include <deque>
#include <functional>
#include <iterator>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

// A timed activity rests compact (its glyph and elapsed time, ticking each second): a call in any bar, a recording only
// in a bar lane. A status (a paused job) rests compact everywhere: its glyph beside the clock.
[[nodiscard]] constexpr bool activityRestsCompact(bool timed, bool call, bool lane, bool status) noexcept {
  return status || (timed && (call || lane));
}

// A live activity hides the banner, except a timed call that sits compact (not hovered, not restless).
[[nodiscard]] constexpr bool activityHidesBanner(bool active, bool timed, bool hovered, bool restless) noexcept {
  return active && (!timed || hovered || restless);
}

// Who shows first. A call stays for as long as it lasts, so an alarm or a critical warning must come before it.
enum class BannerRank : std::uint8_t { Normal, Call, Urgent };

// What the island shows, and the two timers that end it. An OSD outranks everything, except banners that have a place of
// their own (setApart), which show beside it; an activity that hides the
// banner (activityHidesBanner) holds it with its timer paused. Banners are first in, first out: a new one waits until
// the shown one ends. The next message of a chat (`thread`) takes the place of that chat's banner, shown or waiting,
// unless the user is replying to it (hold) or has a reply open on it (setDraft). A banner of a higher rank shows before
// the others and takes the island from a shown one. That one is released, so it does not come back; a call, or one that
// has no timer, that has a reply open, or that nobody could see, waits instead. At most kNormalBanners normal ones are kept, the shown one included: a further one releases the one that
// waits longest (it stays in the notification center). Only a normal one is ever released for a newer one.
// Each banner that leaves the queue is reported once: in Step::ended when it showed and ended, else in Step::released.
// advance() is the one place that promotes a banner and decides whether the banner timer runs.
// BannerT needs `std::uint32_t id`, `std::int32_t timeoutMs` (0 = no timer), `BannerRank rank`, `std::string thread` (empty:
// no chat), `std::uint32_t card` (starts as the id; the same while one chat keeps the card), `std::uint32_t count` (its
// messages, starts at 1) and `bool adds(const BannerT& shown) const` (this update of `shown` brings a new message).
template <typename BannerT, typename OsdT> class IslandQueue {
public:
  enum class Mode : std::uint8_t { Rest, Osd, Activity, Banner };
  enum class TimerCmd : std::uint8_t { Keep, Start, Stop };
  // The shown normal banner and two that peek out behind it.
  static constexpr std::size_t kNormalBanners = 3;
  struct Step {
    TimerCmd banner = TimerCmd::Keep;
    TimerCmd osd = TimerCmd::Keep;
    // The OSD, the current banner or the activity changed; the island must redraw.
    bool changed = false;
    // The shown banner ran its course: its timeout, a swipe, a close or an action.
    std::optional<std::uint32_t> ended;
    // Banners that left the queue without ending: too many newer ones came, or dropped. Newest first.
    std::vector<std::uint32_t> released;
  };

  [[nodiscard]] Mode mode() const noexcept {
    if (m_osd.has_value()) {
      return Mode::Osd;
    }
    if (m_activity) {
      return Mode::Activity;
    }
    return m_banner.has_value() ? Mode::Banner : Mode::Rest;
  }
  [[nodiscard]] const std::optional<OsdT>& osd() const noexcept { return m_osd; }
  [[nodiscard]] const std::optional<BannerT>& banner() const noexcept { return m_banner; }
  [[nodiscard]] const std::deque<BannerT>& queued() const noexcept { return m_queue; }
  [[nodiscard]] bool bannerHidden() const noexcept { return m_activity; }
  // The front banner is on the screen, on its own or beside an OSD.
  [[nodiscard]] bool bannerShows() const noexcept {
    return m_banner.has_value() && !m_activity && (m_apart || !m_osd.has_value());
  }
  [[nodiscard]] bool bannerTimerRunning() const noexcept { return m_bannerTiming; }
  [[nodiscard]] std::optional<std::uint32_t> held() const noexcept { return m_held; }

  // Banners have a place of their own on every output: an OSD leaves them where they are.
  Step setApart(bool apart) {
    if (m_apart == apart) {
      return advance(false);
    }
    m_apart = apart;
    if (m_osd.has_value()) {
      coverBanner();
    }
    return advance(m_osd.has_value());
  }
  // A new OSD value restarts the OSD timer; the current banner goes back to the queue front and restarts later.
  Step showOsd(OsdT content) {
    coverBanner();
    m_osd = std::move(content);
    Step step = advance(true);
    step.osd = TimerCmd::Start;
    return step;
  }
  // The OSD timer fired, or the island can no longer show the OSD.
  Step endOsd() {
    const bool had = m_osd.has_value();
    m_osd.reset();
    Step step = advance(had);
    step.osd = had ? TimerCmd::Stop : TimerCmd::Keep;
    return step;
  }
  // `hidesBanner`: an activity (activityHidesBanner) or an open card hides the banner on every island.
  Step setActivity(bool hidesBanner) {
    const bool changed = m_activity != hidesBanner;
    m_activity = hidesBanner;
    return advance(changed);
  }
  Step push(BannerT banner) {
    if (BannerT* same = sameThread(banner); same != nullptr) {
      return join(*same, std::move(banner));
    }
    Step step = place(std::move(banner));
    std::ranges::copy(trim(), std::back_inserter(step.released));
    return step;
  }
  // Banners waiting behind the shown one that will show after it.
  [[nodiscard]] std::size_t waiting() const noexcept { return m_banner.has_value() ? m_queue.size() : 0; }
  // Replaces the current or queued banner with this id; false when neither holds it. A changed rank moves it as
  // a push would: it is the last of its new rank.
  bool update(BannerT banner, Step& step) {
    const auto carry = [&banner](const BannerT& old) {
      banner.card = old.card;
      banner.count = old.count + (banner.adds(old) ? 1 : 0);
    };
    if (m_banner.has_value() && m_banner->id == banner.id) {
      carry(*m_banner);
      if (m_banner->rank != banner.rank) {
        m_banner.reset();
        step = push(std::move(banner));
        step.changed = true;
        return true;
      }
      m_banner = std::move(banner);
      step = advance(true);
      // A replace is new content: its timeout runs again from now.
      if (m_bannerTiming) {
        step.banner = TimerCmd::Start;
      }
      return true;
    }
    const auto queued = std::ranges::find_if(m_queue, [&banner](const BannerT& b) { return b.id == banner.id; });
    if (queued == m_queue.end()) {
      return false;
    }
    carry(*queued);
    if (queued->rank != banner.rank) {
      m_queue.erase(queued);
      step = push(std::move(banner));
      return true;
    }
    *queued = std::move(banner);
    return true;
  }
  // Holds the current banner until release(), or until it ends or is dropped.
  Step hold() {
    if (m_banner.has_value()) {
      m_held = m_banner->id;
    }
    return advance(false);
  }
  Step release() {
    m_held.reset();
    // A banner of a higher rank that arrived during the hold takes the island now.
    if (m_banner.has_value() && std::ranges::any_of(m_queue, [this](const BannerT& b) { return b.rank > m_banner->rank; })) {
      return yield();
    }
    return advance(false);
  }
  // The banner timer fired, the user swiped, closed or acted on the current banner, or its notification closed. The
  // next one behind it shows.
  Step endBanner() {
    if (!m_banner.has_value()) {
      return advance(false);
    }
    const std::uint32_t ended = m_banner->id;
    m_order.erase(ended);
    if (m_held == ended) {
      m_held.reset();
    }
    m_banner.reset();
    Step step = advance(true);
    step.ended = ended;
    return step;
  }
  // The banner with an open reply field: its chat's next message waits behind it, and a higher rank or a long burst only
  // makes it wait, so what the user typed is not lost. Its timer runs on, unlike a held one's.
  void setDraft(std::optional<std::uint32_t> id) noexcept { m_draft = id; }
  // Drops every banner, current and queued, that matches; the others stay and the next one shows.
  template <typename Pred> Step dropIf(Pred pred) {
    std::vector<std::uint32_t> released;
    const bool current = m_banner.has_value() && pred(*m_banner);
    if (current) {
      m_order.erase(m_banner->id);
      released.push_back(m_banner->id);
      m_banner.reset();
    }
    std::erase_if(m_queue, [this, &pred, &released](const BannerT& b) {
      if (!pred(b)) {
        return false;
      }
      m_order.erase(b.id);
      released.push_back(b.id);
      return true;
    });
    if (m_held.has_value() && (!m_banner.has_value() || m_banner->id != *m_held)
        && std::ranges::none_of(m_queue, [this](const BannerT& b) { return b.id == *m_held; })) {
      m_held.reset();
    }
    Step step = advance(current);
    step.released = std::move(released);
    return step;
  }

private:
  void coverBanner() {
    if (!m_apart && m_banner.has_value()) {
      m_queue.push_front(std::move(*m_banner));
      m_banner.reset();
    }
  }
  // The user is replying to it, or has a reply half written.
  [[nodiscard]] bool kept(const BannerT& b) const noexcept { return b.id == m_held || b.id == m_draft; }
  [[nodiscard]] BannerT* sameThread(const BannerT& banner) {
    const auto same = [&](const BannerT& b) {
      return !banner.thread.empty() && b.thread == banner.thread && b.rank == banner.rank && !kept(b);
    };
    if (m_banner.has_value() && same(*m_banner)) {
      return &*m_banner;
    }
    const auto waiting = std::ranges::find_if(m_queue, same);
    return waiting != m_queue.end() ? &*waiting : nullptr;
  }
  // The next message of a chat takes its banner's card and place.
  Step join(BannerT& same, BannerT banner) {
    const bool shown = m_banner.has_value() && &same == &*m_banner;
    const std::uint32_t old = same.id;
    banner.count = same.count + 1;
    banner.card = same.card;
    const std::uint64_t order = m_order[old];
    m_order.erase(old);
    m_order[banner.id] = order;
    same = std::move(banner);
    Step step = advance(shown);
    if (shown && m_bannerTiming) {
      step.banner = TimerCmd::Start;
    }
    step.released.push_back(old);
    return step;
  }
  // The current banner leaves for one of a higher rank. It waits when the user must still act on it or could not see it.
  Step yield() {
    std::optional<std::uint32_t> covered;
    if (m_banner->rank != BannerRank::Normal || m_banner->timeoutMs == 0 || !bannerShows() || kept(*m_banner)) {
      m_queue.push_front(std::move(*m_banner));
    } else {
      covered = m_banner->id;
      m_order.erase(*covered);
    }
    m_banner.reset();
    Step step = advance(true);
    if (covered.has_value()) {
      step.released.push_back(*covered);
    }
    return step;
  }
  Step place(BannerT banner) {
    m_order[banner.id] = ++m_nextOrder;
    const BannerRank rank = banner.rank;
    m_queue.push_back(std::move(banner));
    if (m_banner.has_value() && rank > m_banner->rank && m_held != m_banner->id) {
      return yield();
    }
    return advance(false);
  }
  // Releases the oldest normal banners over kNormalBanners; a kept one keeps its place.
  std::vector<std::uint32_t> trim() {
    std::vector<std::pair<std::uint64_t, std::uint32_t>> waiting; // arrival, id
    std::size_t stay = m_banner.has_value() && m_banner->rank == BannerRank::Normal ? 1 : 0;
    for (const BannerT& b : m_queue) {
      if (b.rank != BannerRank::Normal) {
        continue;
      }
      if (kept(b)) {
        ++stay;
      } else {
        waiting.emplace_back(m_order[b.id], b.id);
      }
    }
    std::ranges::sort(waiting, std::greater<>{});
    const std::size_t keep = kNormalBanners - std::min(stay, kNormalBanners);
    std::vector<std::uint32_t> released;
    for (std::size_t i = keep; i < waiting.size(); ++i) {
      released.push_back(waiting[i].second);
      m_order.erase(waiting[i].second);
    }
    std::erase_if(m_queue, [&released](const BannerT& b) { return std::ranges::find(released, b.id) != released.end(); });
    return released;
  }
  Step advance(bool changed) {
    bool promoted = false;
    if ((m_apart || !m_osd.has_value()) && !m_banner.has_value() && !m_queue.empty()) {
      auto next = m_held.has_value()
                      ? std::ranges::find_if(m_queue, [this](const BannerT& b) { return b.id == *m_held; })
                      : m_queue.end();
      if (next == m_queue.end()) {
        // The first of the highest rank.
        next = std::ranges::max_element(m_queue, {}, &BannerT::rank);
      }
      m_banner = std::move(*next);
      m_queue.erase(next);
      promoted = true;
    }
    const bool want = bannerShows() && m_banner->timeoutMs != 0 && m_held != m_banner->id;
    Step step{.changed = changed || promoted};
    if (want && (!m_bannerTiming || promoted)) {
      step.banner = TimerCmd::Start;
    } else if (!want && m_bannerTiming) {
      step.banner = TimerCmd::Stop;
    }
    m_bannerTiming = want;
    return step;
  }

  std::optional<OsdT> m_osd;
  std::optional<BannerT> m_banner;
  std::deque<BannerT> m_queue;
  std::unordered_map<std::uint32_t, std::uint64_t> m_order;
  std::uint64_t m_nextOrder = 0;
  std::optional<std::uint32_t> m_held;
  std::optional<std::uint32_t> m_draft;
  bool m_activity = false;
  bool m_apart = false;
  bool m_bannerTiming = false;
};
