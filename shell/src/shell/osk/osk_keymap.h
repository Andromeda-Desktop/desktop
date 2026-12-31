#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

struct xkb_compose_state;
struct xkb_context;
struct xkb_keymap;

// The layouts the on-screen keyboard types with. A key is an evdev code, as on a real keyboard, so its letter, a
// shortcut and what an app receives all follow the layout the computer is set up with.
class OskKeymap {
public:
  struct Symbol {
    std::uint32_t sym = 0;   // XKB keysym
    std::uint32_t utf32 = 0; // 0 for a key that types no character
  };
  struct Position {
    std::uint32_t code = 0;
    bool shift = false;
  };

  // Holds no layout until the first load().
  OskKeymap();
  ~OskKeymap();
  OskKeymap(const OskKeymap&) = delete;
  OskKeymap& operator=(const OskKeymap&) = delete;

  // `seatKeymap`: the seat's keymap text, empty when no keyboard is plugged in. English (US) comes first: a password's
  // symbols are always within reach. `extra` names more xkb layouts to offer ("np").
  void load(const std::string& seatKeymap, const std::vector<std::string>& extra = {});

  [[nodiscard]] std::size_t count() const noexcept { return m_layouts.size(); }
  // "English", "नेपाली": the language, without the layout's variant.
  [[nodiscard]] const std::string& name(std::size_t layout) const { return m_layouts[layout].name; }
  // Whether a layout with xkeyboard-config's full name ("Nepali", "English (US)") is offered.
  [[nodiscard]] bool hasLayout(std::string_view fullName) const;
  [[nodiscard]] Symbol symbol(std::size_t layout, std::uint32_t code, bool shift) const;
  // The capital of a letter, for Caps Lock; other symbols come back unchanged.
  [[nodiscard]] static Symbol upper(Symbol symbol);
  // The key that types `character` in a layout.
  [[nodiscard]] std::optional<Position> find(std::size_t layout, char32_t character) const;
  // What the key shows: the character, or a dead key's accent.
  [[nodiscard]] static std::string legend(Symbol symbol);
  // Every character a key of any layout types, in lower case. Read when the keymap loads.
  [[nodiscard]] const std::u32string& letters() const noexcept { return m_letters; }

  // The keymap a virtual keyboard needs to type in this layout, and the layout's group in it.
  [[nodiscard]] std::string text(std::size_t layout) const;
  [[nodiscard]] std::uint32_t group(std::size_t layout) const { return m_layouts[layout].group; }

  // A dead key and the letter after it make one character. nullopt: wait for the next key.
  [[nodiscard]] std::optional<Symbol> compose(Symbol symbol);
  void resetCompose();

private:
  struct Layout {
    std::string name;
    std::shared_ptr<xkb_keymap> keymap;
    std::uint32_t group = 0;
  };
  bool ensureContext();
  void add(const std::shared_ptr<xkb_keymap>& keymap, std::uint32_t group);
  [[nodiscard]] std::shared_ptr<xkb_keymap> compile(const char* layout) const;

  bool m_contextInitialized = false;
  xkb_context* m_context = nullptr;
  xkb_compose_state* m_compose = nullptr;
  std::vector<Layout> m_layouts;
  std::u32string m_letters;
};
