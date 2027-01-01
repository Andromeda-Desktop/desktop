#include "scene/role_inks.h"

#include "surface/surface_motion.h"

#include <algorithm>
#include <cmath>
#include <iterator>

namespace andromeda {

  namespace {
    // Group ids come from the client, identities from the compositor: they must not meet.
    constexpr std::uint64_t kGroupBit = std::uint64_t{1} << 63;

    std::uint64_t keyOf(const RoleInks::Piece& piece) {
      return piece.glass.group != 0 ? kGroupBit | piece.glass.group : piece.identity;
    }

    double position(glass::Ink ink) { return ink == glass::Ink::Black ? 1.0 : 0.0; }

    void turn(AnimatedValue& value, glass::Ink ink) {
      value.steerSpring(position(ink), SurfaceMotion::springConfig(SurfaceMotion::Curve::SpringAdapt));
    }
  } // namespace

  // How long after its last step glass that its client moves still counts as moving: a few frames.
  constexpr std::chrono::milliseconds kPlaceRest{50};
  constexpr int kArrivalRecheckMs = 16;

  bool opens(const RoleGlass& glass) {
    return glass::choosesAtOpen(glass.becomes) || (glass::choosesAtOpen(glass.from) && glass.progress < 1.0F)
        || (glass::choosesAtOpen(glass.to) && glass.progress > 0.0F);
  }

  std::shared_ptr<SharedInk> InkGroups::join(const void* client, std::uint32_t id) {
    std::erase_if(m_groups, [](const auto& entry) { return entry.second.expired(); });
    auto& known = m_groups[{client, id}];
    std::shared_ptr<SharedInk> ink = known.lock();
    if (ink == nullptr) {
      ink = std::make_shared<SharedInk>();
      known = ink;
    }
    return ink;
  }

  const RoleInks::Group* RoleInks::group(std::uint64_t key) const {
    const auto it = std::ranges::find(m_groups, key, &Group::key);
    return it != m_groups.end() ? &*it : nullptr;
  }

  RoleInks::Group* RoleInks::group(std::uint64_t key) { return const_cast<Group*>(std::as_const(*this).group(key)); }

  const RoleInks::Member* RoleInks::member(std::uint64_t identity) const {
    const auto it = std::ranges::find(m_members, identity, [](const Member& m) { return m.piece.identity; });
    return it != m_members.end() ? &*it : nullptr;
  }

  void RoleInks::decideOpening() {
    std::optional<glass::Ink> ink = m_rules.open;
    if (!ink && m_open.over) {
      ink = glass::nextInk(glass::Ink::White, *m_open.over);
    }
    if (!ink || m_open.ink == ink) {
      return;
    }
    if (m_open.ink) {
      turn(m_open.shown, *ink);
    } else {
      m_open.shown.snap(position(*ink));
    }
    m_open.ink = ink;
  }

  void RoleInks::syncOpening() {
    if (std::ranges::none_of(m_members, [](const Member& m) { return opens(m.piece.glass); })) {
      m_open = {};
      return;
    }
    m_open.comes =
        std::ranges::any_of(m_members, [](const Member& m) { return glass::choosesAtOpen(m.piece.glass.becomes); });
    decideOpening();
  }

  void RoleInks::choose(float bright) {
    if (choosing()) {
      m_open.over = bright;
      decideOpening();
    }
  }

  bool RoleInks::adopt(const RoleInks& parent) {
    if (!choosing() || !parent.m_open.over) {
      return false;
    }
    choose(*parent.m_open.over);
    return true;
  }

  void RoleInks::sync(
      std::span<const Piece> pieces, const InkRules& rules, InkGroups* groups, const void* client
  ) {
    if (m_light != rules.lightScheme) {
      const glass::Ink ink = rules.lightScheme ? glass::Ink::Black : glass::Ink::White;
      if (m_light) {
        turn(m_scheme, ink);
      } else {
        m_scheme.snap(position(ink));
      }
      m_light = rules.lightScheme;
    }
    if (m_shared != groups) {
      // On another output the surface leaves the groups of the last one.
      for (Group& group : m_groups) {
        group.ink->patches.erase(this);
      }
      m_groups.clear();
      m_shared = groups;
    }
    std::vector<Member> members;
    members.reserve(pieces.size());
    for (Group& group : m_groups) {
      group.follows = false;
    }
    for (const Piece& piece : pieces) {
      const Member* known = member(piece.identity);
      Member next = known != nullptr ? *known : Member{};
      if (!piece.shown) {
        next.added.clear();
        next.vote.clear();
        next.small = false;
        next.arrives = false;
      } else if (known != nullptr && glass::followsBackdrop(piece.glass.becomes)) {
        next.arrives = next.arrives || !known->piece.shown;
        m_placed = m_placed || !known->piece.shown || known->piece.place != piece.place;
      }
      next.piece = piece;
      next.key = keyOf(piece);
      Group* owner = group(next.key);
      if (owner == nullptr) {
        auto ink = groups != nullptr && piece.glass.group != 0 ? groups->join(client, piece.glass.group)
                                                               : std::make_shared<SharedInk>();
        const double shown = ink->shown.current();
        owner = &m_groups.emplace_back(Group{.key = next.key, .ink = std::move(ink), .ticked = shown});
      }
      owner->follows = owner->follows || glass::followsBackdrop(piece.glass.from)
          || glass::followsBackdrop(piece.glass.to);
      members.push_back(std::move(next));
    }
    m_members = std::move(members);
    std::erase_if(m_groups, [this](const Group& group) {
      const bool gone = std::ranges::find(m_members, group.key, &Member::key) == m_members.end();
      const bool shown = std::ranges::any_of(m_members, [&group](const Member& m) {
        return m.key == group.key && m.piece.shown;
      });
      if (gone || !group.follows || !shown) {
        group.ink->patches.erase(this);
      }
      if (!gone && !shown && group.ink->patches.empty()) {
        group.ink->hold.leave();
      }
      return gone;
    });
    m_rules = rules;
    syncOpening();
  }

  void RoleInks::addPatch(std::uint64_t identity, float brightness, float area) {
    const auto it = std::ranges::find(m_members, identity, [](const Member& m) { return m.piece.identity; });
    if (it != m_members.end()) {
      it->added.push_back({.brightness = brightness, .area = area});
    }
  }

  void RoleInks::measure(bool moving, adapt::Clock::time_point now, int& dueMs) {
    if (std::exchange(m_placed, false)) {
      m_placedAt = now;
    }
    moving = moving || (m_placedAt && now - *m_placedAt < kPlaceRest);
    for (Member& piece : m_members) {
      const bool follows = glass::followsBackdrop(piece.piece.glass.becomes);
      if (piece.added.empty()) {
        // Glass that is hidden now no longer counts.
        piece.vote.clear();
      } else if (!piece.small || (follows && !piece.piece.grown)) {
        piece.vote.clear();
        if (follows) {
          std::swap(piece.vote, piece.added);
        }
        piece.small = follows && !piece.piece.grown;
      }
      if (!moving && piece.small && !piece.piece.grown) {
        piece.seat = piece.piece.place;
      }
      piece.added.clear();
    }
    for (Group& group : m_groups) {
      SharedInk& ink = *group.ink;
      std::vector<adapt::Patch> own;
      for (const Member& piece : m_members) {
        if (piece.key == group.key) {
          std::ranges::copy(piece.vote, std::back_inserter(own));
        }
      }
      if (own.empty()) {
        ink.patches.erase(this);
        continue;
      }
      ink.patches[this] = std::move(own);
      std::vector<adapt::Patch> all;
      for (const auto& [surface, patches] : ink.patches) {
        std::ranges::copy(patches, std::back_inserter(all));
      }
      const bool first = ink.hold.guesses();
      if (moving && first && ink.hold.decided()) {
        // On its way back in it is over the edge of the screen, not over what it will rest on.
        dueMs = dueMs == 0 ? kArrivalRecheckMs : std::min(dueMs, kArrivalRecheckMs);
        continue;
      }
      if (!ink.hold.measure(adapt::brightOver(all), moving, now, dueMs)) {
        continue;
      }
      if (first) {
        ink.shown.snap(position(ink.hold.ink()));
        group.ticked = ink.shown.current();
      } else {
        turn(ink.shown, ink.hold.ink());
      }
    }
  }

  std::optional<std::array<float, 4>> RoleInks::takeArrival() {
    std::optional<std::array<float, 4>> box;
    for (Member& piece : m_members) {
      const Group* owner = group(piece.key);
      if (!std::exchange(piece.arrives, false) || !piece.seat || owner == nullptr || !owner->ink->hold.guesses()) {
        continue;
      }
      const auto& [x, y, w, h] = *piece.seat;
      if (!box) {
        box = piece.seat;
        continue;
      }
      const float right = std::max((*box)[0] + (*box)[2], x + w);
      const float bottom = std::max((*box)[1] + (*box)[3], y + h);
      const float left = std::min((*box)[0], x);
      const float top = std::min((*box)[1], y);
      box = {left, top, right - left, bottom - top};
    }
    return box;
  }

  void RoleInks::arrive(float bright) {
    for (Group& group : m_groups) {
      SharedInk& ink = *group.ink;
      const bool shown = std::ranges::any_of(m_members, [&group](const Member& m) {
        return m.key == group.key && m.piece.shown;
      });
      if (!group.follows || !shown || !ink.hold.guesses()) {
        continue;
      }
      ink.hold.see(bright);
      ink.shown.snap(position(ink.hold.ink()));
      group.ticked = ink.shown.current();
    }
  }

  void RoleInks::remember(const std::string& workspace) {
    auto& inks = m_remembered[workspace];
    inks.clear();
    for (const Group& group : m_groups) {
      if (group.follows && !group.ink->hold.guesses()) {
        inks.emplace_back(group.key, group.ink->hold.ink());
      }
    }
  }

  void RoleInks::recall(const std::string& workspace, bool undecidedOnly) {
    if (!undecidedOnly) {
      // The backdrop is another one now: what a grown piece measured when small is no longer there.
      for (Member& piece : m_members) {
        piece.small = false;
      }
    }
    const auto it = m_remembered.find(workspace);
    if (it == m_remembered.end()) {
      return;
    }
    for (const auto& [key, ink] : it->second) {
      Group* known = group(key);
      if (known == nullptr || (undecidedOnly && known->ink->hold.decided())) {
        continue;
      }
      SharedInk& shared = *known->ink;
      if (shared.hold.guesses()) {
        shared.shown.snap(position(ink));
        known->ticked = shared.shown.current();
      } else if (shared.hold.ink() != ink) {
        turn(shared.shown, ink);
      }
      shared.hold.take(ink);
    }
  }

  void RoleInks::keepWorkspaces(const std::vector<std::string>& workspaces) {
    std::erase_if(m_remembered, [&workspaces](const auto& entry) {
      return std::ranges::find(workspaces, entry.first) == workspaces.end();
    });
  }

  void RoleInks::reset() {
    for (Group& group : m_groups) {
      group.ink->patches.erase(this);
    }
    m_groups.clear();
    m_members.clear();
    m_open = {};
    m_light.reset();
    m_placed = false;
    m_placedAt.reset();
  }

  float RoleInks::shownOf(glass::Role role, const Group* group) const {
    if (glass::followsBackdrop(role)) {
      return group != nullptr ? static_cast<float>(group->ink->shown.current()) : 0.0F;
    }
    if (glass::choosesAtOpen(role)) {
      return static_cast<float>(m_open.shown.current());
    }
    return glass::followsScheme(role) ? static_cast<float>(m_scheme.current()) : 0.0F;
  }

  float RoleInks::shown(std::uint64_t identity) const {
    const Member* piece = member(identity);
    if (piece == nullptr) {
      return 0.0F;
    }
    const Group* owner = group(piece->key);
    const RoleGlass& glass = piece->piece.glass;
    return std::clamp(std::lerp(shownOf(glass.from, owner), shownOf(glass.to, owner), glass.progress), 0.0F, 1.0F);
  }

  std::vector<RoleInks::Change> RoleInks::takeChanges() {
    std::vector<Change> changes;
    for (Member& piece : m_members) {
      const glass::Role role = piece.piece.glass.becomes;
      const Group* owner = group(piece.key);
      const bool follows = glass::followsBackdrop(role);
      const bool decided = !follows || (owner != nullptr && !owner->ink->hold.guesses());
      glass::Ink ink = glass::Ink::White;
      if (follows) {
        ink = owner != nullptr ? owner->ink->hold.ink() : ink;
      } else if (glass::choosesAtOpen(role)) {
        if (!m_open.ink) {
          continue;
        }
        ink = *m_open.ink;
      } else if (glass::followsScheme(role) && m_light.value_or(false)) {
        ink = glass::Ink::Black;
      }
      if (piece.told != ink || piece.toldRole != role) {
        changes.push_back({
            .identity = piece.piece.identity,
            .ink = ink,
            .animate = piece.told && piece.toldDecided && piece.toldRole == role,
        });
      }
      piece.told = ink;
      piece.toldRole = role;
      piece.toldDecided = decided;
    }
    return changes;
  }

  bool RoleInks::followsBackdrop() const { return std::ranges::any_of(m_groups, &Group::follows); }

  bool RoleInks::flipHeld() const {
    return std::ranges::any_of(m_groups, [](const Group& group) { return group.ink->hold.held(); });
  }

  bool RoleInks::rests(adapt::Clock::time_point now) const {
    return !m_placed && (!m_placedAt || now - *m_placedAt >= kPlaceRest)
        && std::ranges::none_of(m_groups, [](const Group& group) {
             return group.ink->hold.held() || group.ink->hold.guesses();
           });
  }

  bool RoleInks::tick(double nowMsec) {
    const bool opening = m_open.shown.tick(nowMsec);
    bool moved = m_scheme.tick(nowMsec) || opening;
    for (Group& group : m_groups) {
      const bool ticked = group.ink->shown.tick(nowMsec);
      moved = moved || ticked || group.ticked != group.ink->shown.current();
      group.ticked = group.ink->shown.current();
    }
    return moved;
  }

  bool RoleInks::animating() const {
    return m_scheme.animating() || m_open.shown.animating() || std::ranges::any_of(m_groups, [](const Group& group) {
      return group.ink->shown.animating() || group.ticked != group.ink->shown.current();
    });
  }

} // namespace andromeda
