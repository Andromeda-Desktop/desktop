#pragma once

#include "core/animation.h"
#include "layer/adapt_hold.h"
#include "protocols/glass_role.h"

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

  // Role glass as a client declares it (dsk_surface_v1 role, appear and group, v32).
  struct RoleGlass {
    glass::Role from = glass::Role::Bar;
    glass::Role to = glass::Role::Bar;
    // How far the glass is from `from` to `to`, 0 to 1.
    float progress = 0.0F;
    // The one of the two that the glass ends at.
    glass::Role becomes = glass::Role::Bar;
    float appear = 1.0F;
    std::uint32_t group = 0;

    bool operator==(const RoleGlass&) const = default;
  };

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

  // The inks of one surface's role glass; with InkGroups, the only place that decides them. Bar and dock glass follows
  // what lies behind its whole group; every other role follows the colour scheme. Pure logic: no Wayland, no scene.
  class RoleInks {
  public:
    // One piece of glass: a dsk_shape_v1 by its identity, or the surface's own glass as 0.
    struct Piece {
      std::uint64_t identity = 0;
      RoleGlass glass;
      // Bar glass that opened into a card: it takes the group's ink, and its vote stays the one it had when small.
      bool grown = false;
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
    void sync(std::span<const Piece> pieces, bool lightScheme, InkGroups* groups = nullptr, const void* client = nullptr);
    // Adds a measured backdrop part of the piece's group; measure() then decides from all of them.
    void addPatch(std::uint64_t identity, float brightness, float area);
    // Decides every group from the patches added since the last call and what the other surfaces measured. `moving`: the
    // glass or what lies behind it is in motion. `dueMs` gets the ms until a held flip needs another look.
    void measure(bool moving, adapt::Clock::time_point now, int& dueMs);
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
    // What clients have to be told, once per change.
    [[nodiscard]] std::vector<Change> takeChanges();
    [[nodiscard]] bool followsBackdrop() const;
    [[nodiscard]] bool flipHeld() const;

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
    };

    [[nodiscard]] const Group* group(std::uint64_t key) const;
    [[nodiscard]] Group* group(std::uint64_t key);
    [[nodiscard]] const Member* member(std::uint64_t identity) const;
    [[nodiscard]] float shownOf(glass::Role role, const Group* group) const;

    std::vector<Group> m_groups;
    std::vector<Member> m_members;
    InkGroups* m_shared = nullptr;
    std::optional<bool> m_light;
    AnimatedValue m_scheme{0.0};
    std::unordered_map<std::string, std::vector<std::pair<std::uint64_t, glass::Ink>>> m_remembered;
  };

} // namespace andromeda
