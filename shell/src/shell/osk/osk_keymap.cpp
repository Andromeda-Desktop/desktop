#include "shell/osk/osk_keymap.h"

#include "core/log.h"
#include "shell/osk/osk_accents.h"

#include <algorithm>
#include <array>
#include <clocale>
#include <cstdlib>
#include <string_view>
#include <utility>
#include <xkbcommon/xkbcommon-compose.h>
#include <xkbcommon/xkbcommon-keysyms.h>
#include <xkbcommon/xkbcommon.h>

namespace {

  constexpr Logger kLog("osk");
  // XKB key codes are evdev's plus 8.
  constexpr std::uint32_t kXkbOffset = 8;
  // The evdev codes of the keys that type characters: KEY_1 .. KEY_SPACE.
  constexpr std::uint32_t kFirstCode = 2;
  constexpr std::uint32_t kLastCode = 57;

  void appendUtf8(std::string& out, std::uint32_t utf32) {
    char text[8] = {};
    if (xkb_keysym_to_utf8(xkb_utf32_to_keysym(utf32), text, sizeof(text)) > 1) {
      out += text;
    }
  }

  // A mark that goes on the letter before it, in a script whose shaping draws no circle of its own under a lone one.
  bool needsCircle(std::uint32_t c) { return c >= 0x0300 && c <= 0x036F; }

  // Languages by their own name, as the space bar shows them; any other keeps xkeyboard-config's English name.
  constexpr std::array<std::pair<std::string_view, std::string_view>, 12> kOwnNames{{
      {"Arabic", "العربية"},
      {"French", "Français"},
      {"German", "Deutsch"},
      {"Hindi", "हिन्दी"},
      {"Italian", "Italiano"},
      {"Japanese", "日本語"},
      {"Korean", "한국어"},
      {"Nepali", "नेपाली"},
      {"Portuguese", "Português"},
      {"Russian", "Русский"},
      {"Spanish", "Español"},
      {"Ukrainian", "Українська"},
  }};

} // namespace

OskKeymap::OskKeymap() = default;

bool OskKeymap::ensureContext() {
  if (m_contextInitialized) {
    return m_context != nullptr;
  }
  m_contextInitialized = true;
  m_context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
  if (m_context == nullptr) {
    kLog.warn("no xkb context; the on-screen keyboard has no letters");
    return false;
  }
  const char* locale = std::setlocale(LC_CTYPE, nullptr);
  if (auto* table = xkb_compose_table_new_from_locale(
          m_context, locale != nullptr ? locale : "C", XKB_COMPOSE_COMPILE_NO_FLAGS
      )) {
    m_compose = xkb_compose_state_new(table, XKB_COMPOSE_STATE_NO_FLAGS);
    xkb_compose_table_unref(table);
  }
  return true;
}

OskKeymap::~OskKeymap() {
  m_layouts.clear();
  xkb_compose_state_unref(m_compose);
  xkb_context_unref(m_context);
}

std::shared_ptr<xkb_keymap> OskKeymap::compile(const char* layout) const {
  // Rules, model and options are pinned, as in VirtualKeyboardService: the compositor compiles this text again.
  const xkb_rule_names names{.rules = "evdev", .model = "pc105", .layout = layout, .variant = nullptr, .options = ""};
  return {xkb_keymap_new_from_names(m_context, &names, XKB_KEYMAP_COMPILE_NO_FLAGS), xkb_keymap_unref};
}

void OskKeymap::add(const std::shared_ptr<xkb_keymap>& keymap, std::uint32_t group) {
  const char* full = xkb_keymap_layout_get_name(keymap.get(), group);
  if (full == nullptr) {
    return;
  }
  std::string name = full;
  if (const auto variant = name.find(" ("); variant != std::string::npos && variant > 0) {
    name.resize(variant);
  }
  if (const auto* const own = std::ranges::find(kOwnNames, name, [](const auto& entry) { return entry.first; });
      own != kOwnNames.end()) {
    name = own->second;
  }
  const bool known = std::ranges::any_of(m_layouts, [&](const Layout& layout) { return layout.name == name; });
  if (!known) {
    m_layouts.push_back({std::move(name), keymap, group});
  }
}

void OskKeymap::load(const std::string& seatKeymap, const std::vector<std::string>& extra) {
  m_layouts.clear();
  resetCompose();
  if (!ensureContext()) {
    return;
  }
  if (const auto english = compile("us")) {
    add(english, 0);
  }
  if (!seatKeymap.empty()) {
    const std::shared_ptr<xkb_keymap> seat{
        xkb_keymap_new_from_string(
            m_context, seatKeymap.c_str(), XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS
        ),
        xkb_keymap_unref
    };
    if (seat != nullptr) {
      for (xkb_layout_index_t group = 0; group < xkb_keymap_num_layouts(seat.get()); ++group) {
        add(seat, group);
      }
    }
  }
  for (const std::string& layout : extra) {
    if (const auto keymap = compile(layout.c_str())) {
      add(keymap, 0);
    }
  }
  m_letters.clear();
  for (std::size_t layout = 0; layout < m_layouts.size(); ++layout) {
    for (std::uint32_t code = kFirstCode; code <= kLastCode; ++code) {
      for (const bool shift : {false, true}) {
        if (const std::uint32_t typed = symbol(layout, code, shift).utf32; typed != 0) {
          m_letters += oskLower(typed);
        }
      }
    }
  }
}

bool OskKeymap::hasLayout(std::string_view fullName) const {
  return std::ranges::any_of(m_layouts, [fullName](const Layout& layout) {
    const char* name = xkb_keymap_layout_get_name(layout.keymap.get(), layout.group);
    return name != nullptr && fullName == name;
  });
}

OskKeymap::Symbol OskKeymap::symbol(std::size_t layout, std::uint32_t code, bool shift) const {
  if (layout >= m_layouts.size() || code == 0) {
    return {};
  }
  const Layout& in = m_layouts[layout];
  xkb_keymap* keymap = in.keymap.get();
  const xkb_keycode_t key = code + kXkbOffset;
  const xkb_layout_index_t groups = xkb_keymap_num_layouts_for_key(keymap, key);
  if (groups == 0) {
    return {};
  }
  const xkb_layout_index_t group = in.group < groups ? in.group : 0;
  const xkb_level_index_t levels = xkb_keymap_num_levels_for_key(keymap, key, group);
  const xkb_keysym_t* syms = nullptr;
  if (levels == 0 || xkb_keymap_key_get_syms_by_level(keymap, key, group, shift && levels > 1 ? 1 : 0, &syms) < 1) {
    return {};
  }
  return {syms[0], xkb_keysym_to_utf32(syms[0])};
}

OskKeymap::Symbol OskKeymap::upper(Symbol symbol) {
  const xkb_keysym_t sym = xkb_keysym_to_upper(symbol.sym);
  return sym == symbol.sym ? symbol : Symbol{sym, xkb_keysym_to_utf32(sym)};
}

std::optional<OskKeymap::Position> OskKeymap::find(std::size_t layout, char32_t character) const {
  for (std::uint32_t code = kFirstCode; code <= kLastCode; ++code) {
    for (const bool shift : {false, true}) {
      if (symbol(layout, code, shift).utf32 == static_cast<std::uint32_t>(character)) {
        return Position{code, shift};
      }
    }
  }
  return std::nullopt;
}

std::string OskKeymap::legend(Symbol symbol) {
  std::string out;
  if (symbol.utf32 == 0) {
    // "dead_acute" shows as the accent it adds.
    char name[64] = {};
    constexpr std::string_view kDead = "dead_";
    if (xkb_keysym_get_name(symbol.sym, name, sizeof(name)) > 0 && std::string_view(name).starts_with(kDead)) {
      std::string accent = name + kDead.size();
      // The two accents whose own key has another name.
      accent = accent == "circumflex" ? "asciicircum" : accent == "tilde" ? "asciitilde" : accent;
      appendUtf8(out, xkb_keysym_to_utf32(xkb_keysym_from_name(accent.c_str(), XKB_KEYSYM_NO_FLAGS)));
    }
    return out;
  }
  // The two joiners have no shape; Indic layouts have them on a key.
  if (symbol.utf32 == 0x200C || symbol.utf32 == 0x200D) {
    return symbol.utf32 == 0x200C ? "ZWNJ" : "ZWJ";
  }
  if (needsCircle(symbol.utf32)) {
    out = "\u25CC";
  }
  appendUtf8(out, symbol.utf32);
  return out;
}

std::string OskKeymap::text(std::size_t layout) const {
  if (layout >= m_layouts.size()) {
    return {};
  }
  char* raw = xkb_keymap_get_as_string(m_layouts[layout].keymap.get(), XKB_KEYMAP_FORMAT_TEXT_V1);
  std::string out = raw != nullptr ? raw : "";
  std::free(raw);
  return out;
}

std::optional<OskKeymap::Symbol> OskKeymap::compose(Symbol symbol) {
  if (!ensureContext() || m_compose == nullptr
      || xkb_compose_state_feed(m_compose, symbol.sym) == XKB_COMPOSE_FEED_IGNORED) {
    return symbol;
  }
  switch (xkb_compose_state_get_status(m_compose)) {
  case XKB_COMPOSE_COMPOSING:
    return std::nullopt;
  case XKB_COMPOSE_COMPOSED: {
    const xkb_keysym_t sym = xkb_compose_state_get_one_sym(m_compose);
    xkb_compose_state_reset(m_compose);
    return Symbol{sym, xkb_keysym_to_utf32(sym)};
  }
  case XKB_COMPOSE_CANCELLED:
    xkb_compose_state_reset(m_compose);
    return symbol;
  case XKB_COMPOSE_NOTHING:
    break;
  }
  return symbol;
}

void OskKeymap::resetCompose() {
  if (m_compose != nullptr) {
    xkb_compose_state_reset(m_compose);
  }
}
