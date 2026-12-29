#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

// Keeps the user's own override values at `paths` and outside values at `outside` across grouped commits (a Desktop
// Layout row): Save copies them to the state file once the commit lands, Restore puts `paths` back inside the commit
// (leaving `outside` for the caller via stashedOutside) and drops the stash.
struct OverrideStash {
  enum class Op : std::uint8_t { Save, Restore };
  Op op = Op::Save;
  std::string owner;
  std::vector<std::vector<std::string>> paths;
  std::vector<std::pair<std::vector<std::string>, std::string>> outside;
};
