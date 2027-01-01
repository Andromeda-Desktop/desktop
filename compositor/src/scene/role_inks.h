#pragma once

#include "core/animation.h"
#include "protocols/glass_role.h"
#include "scene/adapt_hold.h"

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace andromeda {

  // Role glass as a client declares it (dsk_surface_v1 role and group, v32).
  struct RoleGlass {
    glass::Role from = glass::Role::Bar;
    glass::Role to = glass::Role::Bar;
    // How far the glass is from `from` to `to`, 0 to 1.
    float progress = 0.0F;
    // The one of the two that the glass ends at.
    glass::Role becomes = glass::Role::Bar;
    std::uint32_t group = 0;

    bool operator==(const RoleGlass&) const = default;
  };

  // True while the glass is, or crosses to or from, a role that chooses at open (glass::choosesAtOpen).
  [[nodiscard]] bool opens(const RoleGlass& glass);

  // One ink that follows its backdrop, shared by every surface that has a piece of the group.
  struct SharedInk {
    adapt::InkHold hold{};
    // 0 white, 1 black, between them while it turns.
    AnimatedValue shown{0.0};
    // What each surface last measured behind its pieces, by its RoleInks.
    std::unordered_map<const void*, std::vector<adapt::Patch>> patches{};
  };

  // The shared inks of one output: a group is one client's id there, so the bar and the island beside it, two surfaces,
  // turn together. A group lives as long as a surface uses it.
  class InkGroups {
  public:
    [[nodiscard]] std::shared_ptr<SharedInk> join(const void* client, std::uint32_t id);

  private:
    std::map<std::pair<const void*, std::uint32_t>, std::weak_ptr<SharedInk>> m_groups;
  };

  // What the scheme and the glass settings say about inks.
  struct InkRules {
    bool lightScheme = false;
    // glass::openInk; empty: glass that chooses at open takes its ink from what lies behind it.
    std::optional<glass::Ink> open = glass::Ink::White;
    // Glass that opens looks at what lies behind it.
    bool looks = false;

    bool operator==(const InkRules&) const = default;
  };

  // The inks of one surface's role glass; with InkGroups, the only place that decides them. Bar and dock glass follows
  // what lies behind its whole group. Glass that opens (glass::choosesAtOpen) keeps, for the whole surface, the brightness
  // it opened over until the last such piece is gone: its ink and its smoke come from there. Pure logic: no Wayland, no
  // scene.
  class RoleInks {
  public:
    // One piece of glass: a dsk_shape_v1 by its identity, or the surface's own glass as 0.
    struct Piece {
      std::uint64_t identity = 0;
      RoleGlass glass;
      // Bar glass that opened into a card: it takes the group's ink, and its vote stays the one it had when small.
      bool grown = false;
      // False while the client keeps it empty or invisible: it has no backdrop then.
      bool shown = true;
      // Its box on the surface. A client that moves its glass itself sends a new one per frame.
      std::array<float, 4> place{};
    };
    struct Change {
      std::uint64_t identity;
      glass::Ink ink;
      // False when the client shows it at once: the first ink, the first measurement, or the ink of a new role.
      bool animate;
    };

    RoleInks() = default;
    ~RoleInks() { reset(); }
    RoleInks(const RoleInks&) = delete;
    RoleInks& operator=(const RoleInks&) = delete;

    // The pieces the surface has now; `groups` of the output it is on, for its `client`. Groups and pieces that are gone
    // are forgotten.
    void sync(
        std::span<const Piece> pieces, const InkRules& rules, InkGroups* groups = nullptr, const void* client = nullptr
    );
    // True while glass that opens does not know what it opens over: choose() or adopt() tells it.
    [[nodiscard]] bool choosing() const { return m_rules.looks && m_open.comes && !m_open.over; }
    // `bright` as for glass::nextInk.
    void choose(float bright);
    // Takes what `parent` opened over, so a submenu matches its menu. False when that has no such glass.
    bool adopt(const RoleInks& parent);
    // What the glass opened over, once it is known.
    [[nodiscard]] const std::optional<float>& openedOver() const { return m_open.over; }
    // glass::smoke of the glass that opened, for glass::recipe.
    [[nodiscard]] float smoke() const { return m_open.over ? glass::smoke(*m_open.over) : 0.0F; }
    // Adds a measured backdrop part of the piece's group; measure() then decides from all of them.
    void addPatch(std::uint64_t identity, float brightness, float area);
    // Decides every group from the patches added since the last call and what the other surfaces measured. `moving`: the
    // glass or what lies behind it is in motion; so is glass whose place changed since the last call. `dueMs` gets the ms
    // until a held flip needs another look.
    void measure(bool moving, adapt::Clock::time_point now, int& dueMs);
    // Glass that follows its backdrop came back since the last call: the box on the surface where it rested before, to look
    // behind before it slides there. arrive() tells what was seen, `bright` as for glass::nextInk.
    [[nodiscard]] std::optional<std::array<float, 4>> takeArrival();
    void arrive(float bright);
    // The inks this surface settled on over `workspace`, taken again when a slide toward it starts, or by the groups
    // with no measurement yet (`undecidedOnly`).
    void remember(const std::string& workspace);
    void recall(const std::string& workspace, bool undecidedOnly = false);
    void keepWorkspaces(const std::vector<std::string>& workspaces);
    [[nodiscard]] std::size_t rememberedWorkspaces() const { return m_remembered.size(); }
    // Back to no measurement and nothing told, as before the first map.
    void reset();

    // The ink the piece's glass shows now: 0 white, 1 black, between them while it turns.
    [[nodiscard]] float shown(std::uint64_t identity) const;
    // What clients have to be told, once per change. An ink not chosen yet is told once it is.
    [[nodiscard]] std::vector<Change> takeChanges();
    [[nodiscard]] bool followsBackdrop() const;
    [[nodiscard]] bool flipHeld() const;
    // measure() with the same patches changes nothing more: every group decided, no flip held, the glass in its place.
    [[nodiscard]] bool rests(adapt::Clock::time_point now) const;

    // True when an ink moved since the last tick, also by another surface of its group.
    bool tick(double nowMsec);
    [[nodiscard]] bool animating() const;

  private:
    struct Group {
      std::uint64_t key = 0;
      bool follows = false;
      std::shared_ptr<SharedInk> ink;
      // The value of `ink->shown` at the last tick.
      double ticked = 0.0;
    };
    struct Member {
      Piece piece;
      std::uint64_t key = 0;
      std::optional<glass::Ink> told{};
      glass::Role toldRole = glass::Role::Bar;
      bool toldDecided = false;
      // Measured since the last measure(), and what counts for the group. `small`: that was measured before it grew.
      std::vector<adapt::Patch> added{};
      std::vector<adapt::Patch> vote{};
      bool small = false;
      // Where it was last measured at rest.
      std::optional<std::array<float, 4>> seat{};
      bool arrives = false;
    };

    [[nodiscard]] const Group* group(std::uint64_t key) const;
    [[nodiscard]] Group* group(std::uint64_t key);
    [[nodiscard]] const Member* member(std::uint64_t identity) const;
    struct Opening {
      // One of its pieces is there to stay: a spring that crosses back out of such a role chooses nothing.
      bool comes = false;
      std::optional<float> over{};
      std::optional<glass::Ink> ink{};
      AnimatedValue shown{0.0};
    };
    [[nodiscard]] float shownOf(glass::Role role, const Group* group) const;
    void syncOpening();
    void decideOpening();

    InkRules m_rules;
    Opening m_open;
    std::vector<Group> m_groups;
    std::vector<Member> m_members;
    InkGroups* m_shared = nullptr;
    std::optional<bool> m_light;
    // A shown piece that follows its backdrop changed its place since the last measure(), and when one last did.
    bool m_placed = false;
    std::optional<adapt::Clock::time_point> m_placedAt;
    AnimatedValue m_scheme{0.0};
    std::unordered_map<std::string, std::vector<std::pair<std::uint64_t, glass::Ink>>> m_remembered;
  };

} // namespace andromeda
