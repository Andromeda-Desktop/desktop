#pragma once

#include "output/display_store.h"
#include "util/private_state_file.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace andromeda {

  // The layout last applied for each set of connected outputs, newest first, keyed by the set of saved output names
  // (savedOutputName). Stored as {"version":1,"layouts":[{"outputs":[{"name":…,"enabled":…,…}]}]}.
  class DisplayLayouts {
  public:
    static constexpr size_t kMaxLayouts = 16;

    // nullopt for malformed JSON; an empty text is no layouts.
    [[nodiscard]] static std::optional<DisplayLayouts> parse(std::string_view json);
    [[nodiscard]] std::string serialize() const;

    // The layout of exactly the outputs `names`, in any order; nullptr when none is saved.
    [[nodiscard]] const std::vector<SavedOutput>* find(std::vector<std::string> names) const;
    // Saves `outputs` as the layout of their name set and makes it the newest; the oldest drops past kMaxLayouts.
    // `outputs` must have distinct names.
    void remember(std::vector<SavedOutput> outputs);

    [[nodiscard]] size_t size() const { return m_layouts.size(); }

  private:
    std::vector<std::vector<SavedOutput>> m_layouts; // each sorted by name
  };

  // display-layouts.json, an owner-only state file. Loaded: valid or missing. Unreadable: unsafe or malformed, or no
  // state directory; the store then keeps no layouts and never writes the file.
  class DisplayLayoutStore {
  public:
    enum class Status : uint8_t { Unloaded, Loaded, Unreadable };

    DisplayLayoutStore(wl_event_loop* loop, std::filesystem::path path);
    // $XDG_STATE_HOME/andromeda/display-layouts.json.
    [[nodiscard]] static std::filesystem::path defaultPath();

    void load();
    [[nodiscard]] const std::vector<SavedOutput>* find(std::vector<std::string> names) const {
      return m_layouts.find(std::move(names));
    }
    // Memory at once; the file on the saver thread, merged with what it holds then.
    void remember(std::vector<SavedOutput> outputs);
    [[nodiscard]] Status status() const { return m_status; }

  private:
    Status m_status = Status::Unloaded;
    DisplayLayouts m_layouts;
    private_state::Saver m_saver;
  };

  // False when two outputs share a saved name (identical monitors without a serial): such a set has no layout.
  [[nodiscard]] bool distinctOutputNames(std::span<const std::string> names);

} // namespace andromeda
