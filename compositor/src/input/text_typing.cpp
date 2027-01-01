#include "input/text_typing.h"

#include <algorithm>
#include <array>
#include <format>
#include <iterator>
#include <linux/input-event-codes.h>
#include <map>
#include <memory>
#include <utility>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace andromeda {

  namespace {

    using State = std::unique_ptr<xkb_state, decltype(&xkb_state_unref)>;

    // A state is what knows how a key with fewer layouts than the keyboard wraps.
    State stateIn(xkb_keymap* keymap, xkb_layout_index_t layout) {
      State state(xkb_state_new(keymap), &xkb_state_unref);
      if (state != nullptr) {
        xkb_state_update_mask(state.get(), 0, 0, 0, 0, 0, layout);
      }
      return state;
    }

    xkb_mod_mask_t modifierBit(xkb_keymap* keymap, const char* name) {
      const xkb_mod_index_t index = xkb_keymap_mod_get_index(keymap, name);
      return index == XKB_MOD_INVALID ? 0 : xkb_mod_mask_t{1} << index;
    }

    std::optional<TypedKey> findKey(xkb_state* state, xkb_keysym_t keysym) {
      xkb_keymap* keymap = xkb_state_get_keymap(state);
      // A level behind Control, Alt or Super would reach the client as a shortcut.
      const xkb_mod_mask_t allowed = modifierBit(keymap, XKB_MOD_NAME_SHIFT)
          | modifierBit(keymap, "Mod3")
          | modifierBit(keymap, "Mod5");
      std::optional<TypedKey> best;
      xkb_level_index_t bestLevel = XKB_LEVEL_INVALID;
      for (xkb_keycode_t key = xkb_keymap_min_keycode(keymap); key <= xkb_keymap_max_keycode(keymap); ++key) {
        const xkb_layout_index_t layout = xkb_state_key_get_layout(state, key);
        if (layout == XKB_LAYOUT_INVALID) {
          continue;
        }
        const xkb_level_index_t levels =
            std::min(bestLevel, xkb_keymap_num_levels_for_key(keymap, key, layout));
        for (xkb_level_index_t level = 0; level < levels; ++level) {
          const xkb_keysym_t* syms = nullptr;
          if (xkb_keymap_key_get_syms_by_level(keymap, key, layout, level, &syms) != 1 || syms[0] != keysym) {
            continue;
          }
          if (level == 0) {
            return TypedKey{.keycode = key - 8, .mods = 0};
          }
          std::array<xkb_mod_mask_t, 16> masks{};
          const std::size_t count =
              xkb_keymap_key_get_mods_for_level(keymap, key, layout, level, masks.data(), masks.size());
          const auto end = masks.begin() + static_cast<std::ptrdiff_t>(count);
          const auto usable =
              std::find_if(masks.begin(), end, [allowed](xkb_mod_mask_t mask) { return (mask & ~allowed) == 0; });
          if (usable != end) {
            best = TypedKey{.keycode = key - 8, .mods = *usable};
            bestLevel = level;
            break;
          }
        }
      }
      return best;
    }

    std::vector<char32_t> decode(std::string_view text) {
      std::vector<char32_t> out;
      for (std::size_t i = 0; i < text.size();) {
        const auto lead = static_cast<unsigned char>(text[i]);
        const std::size_t length = lead < 0x80 ? 1 : lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : 2;
        char32_t codepoint = length == 1 ? lead : lead & (0xFFU >> (length + 1));
        for (std::size_t j = 1; j < length && i + j < text.size(); ++j) {
          codepoint = (codepoint << 6) | (static_cast<unsigned char>(text[i + j]) & 0x3FU);
        }
        i += length;
        out.push_back(codepoint);
      }
      return out;
    }

    xkb_keysym_t keysymFor(char32_t codepoint) {
      return codepoint == U'\n' ? XKB_KEY_Return
          : codepoint == U'\t'  ? XKB_KEY_Tab
                                : xkb_utf32_to_keysym(codepoint);
    }

    // The keys of the printable block. A browser may act on where a key sits, so text never goes on Escape, Backspace,
    // Enter or a modifier.
    constexpr auto kSlots = std::to_array<uint32_t>({
        KEY_1,         KEY_2,          KEY_3,         KEY_4,     KEY_5,          KEY_6,         KEY_7,
        KEY_8,         KEY_9,          KEY_0,         KEY_MINUS, KEY_EQUAL,      KEY_Q,         KEY_W,
        KEY_E,         KEY_R,          KEY_T,         KEY_Y,     KEY_U,          KEY_I,         KEY_O,
        KEY_P,         KEY_LEFTBRACE,  KEY_RIGHTBRACE, KEY_A,    KEY_S,          KEY_D,         KEY_F,
        KEY_G,         KEY_H,          KEY_J,         KEY_K,     KEY_L,          KEY_SEMICOLON, KEY_APOSTROPHE,
        KEY_GRAVE,     KEY_BACKSLASH,  KEY_Z,         KEY_X,     KEY_C,          KEY_V,         KEY_B,
        KEY_N,         KEY_M,          KEY_COMMA,     KEY_DOT,   KEY_SLASH,      KEY_102ND,
    });
    // Real modifiers have fixed bits: Shift the first, Mod5 the eighth.
    constexpr std::array<xkb_mod_mask_t, 4> kLevelMods{0, 1U << 0U, 1U << 7U, (1U << 0U) | (1U << 7U)};
    constexpr std::size_t kCapacity = kSlots.size() * kLevelMods.size();

    // A character with a key of its own on every keyboard keeps it.
    std::optional<uint32_t> ownKey(xkb_keysym_t sym) {
      switch (sym) {
      case XKB_KEY_Return:
        return KEY_ENTER;
      case XKB_KEY_Tab:
        return KEY_TAB;
      case XKB_KEY_space:
        return KEY_SPACE;
      default:
        return std::nullopt;
      }
    }

    class TextKeymap {
    public:
      // nullopt when the keymap is full.
      std::optional<TypedKey> add(xkb_keysym_t sym) {
        if (const std::optional<uint32_t> own = ownKey(sym)) {
          m_own.emplace(*own, sym);
          return TypedKey{.keycode = *own, .mods = 0};
        }
        auto found = std::ranges::find(m_syms, sym);
        if (found == m_syms.end()) {
          if (m_syms.size() == kCapacity) {
            return std::nullopt;
          }
          found = m_syms.insert(m_syms.end(), sym);
        }
        const auto index = static_cast<std::size_t>(found - m_syms.begin());
        return TypedKey{.keycode = kSlots[index % kSlots.size()], .mods = kLevelMods[index / kSlots.size()]};
      }

      [[nodiscard]] std::string text() const {
        std::string codes;
        std::string symbols;
        const auto out = std::back_inserter(symbols);
        const auto declare = [&codes](uint32_t keycode) {
          std::format_to(std::back_inserter(codes), "<K{0}> = {0};\n", keycode + 8);
        };
        for (const auto& [keycode, sym] : m_own) {
          declare(keycode);
          std::format_to(out, "key <K{}> {{ type = \"TEXT\", symbols[Group1] = [ {:#x} ] }};\n", keycode + 8, sym);
        }
        for (std::size_t slot = 0; slot < std::min(m_syms.size(), kSlots.size()); ++slot) {
          declare(kSlots[slot]);
          std::format_to(out, "key <K{}> {{ type = \"TEXT\", symbols[Group1] = [ ", kSlots[slot] + 8);
          for (std::size_t at = slot; at < m_syms.size(); at += kSlots.size()) {
            std::format_to(out, "{}{:#x}", at == slot ? "" : ", ", m_syms[at]);
          }
          symbols += " ] };\n";
        }
        return std::format(
            "xkb_keymap {{\n"
            "xkb_keycodes \"text\" {{\nminimum = 8;\nmaximum = 255;\n{}}};\n"
            "xkb_types \"text\" {{\ntype \"TEXT\" {{\nmodifiers = Shift+Mod5;\nmap[Shift] = Level2;\n"
            "map[Mod5] = Level3;\nmap[Shift+Mod5] = Level4;\nlevel_name[Level1] = \"1\";\n"
            "level_name[Level2] = \"2\";\nlevel_name[Level3] = \"3\";\nlevel_name[Level4] = \"4\";\n}};\n}};\n"
            "xkb_compatibility \"text\" {{ }};\n"
            "xkb_symbols \"text\" {{\n{}}};\n"
            "}};\n",
            codes, symbols
        );
      }

    private:
      std::vector<xkb_keysym_t> m_syms; // by slot, then by level
      std::map<uint32_t, xkb_keysym_t> m_own;
    };

  } // namespace

  std::optional<TypedKey> keyForKeysym(xkb_keymap* keymap, xkb_layout_index_t layout, xkb_keysym_t keysym) {
    const State state = stateIn(keymap, layout);
    return state != nullptr ? findKey(state.get(), keysym) : std::nullopt;
  }

  size_t characterCount(std::string_view text) {
    return static_cast<size_t>(std::ranges::count_if(text, [](char c) {
      return (static_cast<unsigned char>(c) & 0xC0U) != 0x80U;
    }));
  }

  TypingPlan planTyping(xkb_keymap* keymap, xkb_layout_index_t layout, std::string_view text, bool replaceKeymap) {
    TypingPlan plan;
    const State state = stateIn(keymap, layout);
    if (state == nullptr) {
      return plan;
    }
    std::vector<xkb_keysym_t> syms;
    TypedRun own;
    std::vector<char32_t> lacking;
    std::map<xkb_keysym_t, std::optional<TypedKey>> looked;
    for (const char32_t codepoint : decode(text)) {
      const xkb_keysym_t sym = keysymFor(codepoint);
      if (sym == XKB_KEY_NoSymbol) {
        plan.dropped.push_back(codepoint);
        continue;
      }
      syms.push_back(sym);
      auto [entry, fresh] = looked.try_emplace(sym);
      if (fresh) {
        entry->second = findKey(state.get(), sym);
      }
      if (entry->second) {
        own.keys.push_back(*entry->second);
      } else {
        lacking.push_back(codepoint);
      }
    }
    if (lacking.empty() || !replaceKeymap) {
      plan.dropped.insert(plan.dropped.end(), lacking.begin(), lacking.end());
      if (!own.keys.empty()) {
        plan.runs.push_back(std::move(own));
      }
      return plan;
    }
    TextKeymap temporary;
    TypedRun run;
    for (const xkb_keysym_t sym : syms) {
      std::optional<TypedKey> key = temporary.add(sym);
      if (!key) {
        run.keymap = temporary.text();
        plan.runs.push_back(std::exchange(run, {}));
        temporary = {};
        key = temporary.add(sym);
      }
      run.keys.push_back(*key);
    }
    run.keymap = temporary.text();
    plan.runs.push_back(std::move(run));
    return plan;
  }

} // namespace andromeda
