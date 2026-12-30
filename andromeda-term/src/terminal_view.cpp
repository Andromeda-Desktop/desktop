#include "terminal_view.h"
#include "terminal_interactions.h"
#include "core/sys/sys.h"
#include "protocols/uri.h"
#include "platform/input_events.h"
#include "core/input/pointer_axis.h"

#include "platform/a11y_roots.h"
#include "render/scene/accessible.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "core/input/key_modifiers.h"
#include "key_map.h"
#include "kitty_images.h"
#include "link_finder.h"
#include "render/animation/motion_service.h"
#include "render/core/renderer.h"
#include "render/scene/input_area.h"
#include "render/scene/rect_node.h"
#include "render/core/thumbnail_service.h"
#include "core/files/file_info.h"
#include "ui/files/file_format.h"
#include "core/text_clipboard.h"
#include "ui/builders.h"
#include "ui/controls/input.h"
#include "ui/controls/scrollbar.h"
#include "ui/contrast.h"
#include "ui/palette.h"
#include "time/time_format.h"
#include "motion/desk_motion.h"
#include "ui/style.h"
#include "util/string_utils.h"
#include "render/scene/text_input_service.h"
#include "tokens/terminal.h"
#include "tokens/tooltip.h"

#include "core/input/cursor_shape.h"

#include <glib.h>
#include <unistd.h>
#include "core/input/input_codes.h"


#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <numeric>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>

namespace term {

  namespace {

    constexpr Logger kLog("terminal");

    // The grid inside its card, below the caption (split mockup .card2 .grid).
    const float& kInset = Tokens::spaceP16;
    constexpr float kTopInset = 0.0F;
    const float& kBottomInset = Tokens::spaceP12;

    std::uint32_t pack(GhosttyColorRgb c) { return (std::uint32_t(c.r) << 16) | (std::uint32_t(c.g) << 8) | c.b; }

    // The OSC 8 URI of a viewport cell; empty without a link.
    std::string hyperlinkUri(GhosttyTerminal t, int x, std::uint32_t y) {
      const GhosttyPointCoordinate at{.x = static_cast<std::uint16_t>(x), .y = y};
      GhosttyGridRef ref{};
      std::size_t len = 0;
      if (ghostty_terminal_grid_ref(t, {.tag = GHOSTTY_POINT_TAG_VIEWPORT, .value = {.coordinate = at}}, &ref)
              != GHOSTTY_SUCCESS
          || ghostty_grid_ref_hyperlink_uri(&ref, nullptr, 0, &len) != GHOSTTY_OUT_OF_SPACE) {
        return {};
      }
      std::string uri(len, '\0');
      return ghostty_grid_ref_hyperlink_uri(&ref, reinterpret_cast<std::uint8_t*>(uri.data()), len, &len) == GHOSTTY_SUCCESS
                 ? uri
                 : std::string();
    }

    GhosttyColorRgb unpack(std::uint32_t rgb) {
      return {static_cast<std::uint8_t>(rgb >> 16), static_cast<std::uint8_t>(rgb >> 8), static_cast<std::uint8_t>(rgb)};
    }

    using themes::mix;
    using themes::over;

    std::vector<char32_t> decodeUtf8(std::string_view s) {
      std::vector<char32_t> out;
      for (std::size_t i = 0; i < s.size();) {
        const auto b = static_cast<unsigned char>(s[i]);
        const int len = b < 0x80 ? 1 : (b >> 5) == 0x6 ? 2 : (b >> 4) == 0xE ? 3 : (b >> 3) == 0x1E ? 4 : 1;
        char32_t cp = len == 1 ? b : b & (0x7F >> len);
        for (int k = 1; k < len && i + k < s.size(); ++k) {
          cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3F);
        }
        out.push_back(cp);
        i += static_cast<std::size_t>(len);
      }
      return out;
    }

    GhosttyMods ghosttyMods(std::uint32_t mods) {
      GhosttyMods out = 0;
      out |= (mods & KeyMod::Shift) != 0 ? GHOSTTY_MODS_SHIFT : 0;
      out |= (mods & KeyMod::Ctrl) != 0 ? GHOSTTY_MODS_CTRL : 0;
      out |= (mods & KeyMod::Alt) != 0 ? GHOSTTY_MODS_ALT : 0;
      return out;
    }

    // Block elements and powerline shapes (with the Nerd Font extras) join the colours of the cells beside them, so
    // their ink keeps its exact colour.
    bool joinsCells(std::uint32_t cp) {
      return (cp >= 0x2580 && cp <= 0x259F) || (cp >= 0xE0B0 && cp <= 0xE0D7);
    }

    // The grid at alpha over the window glass (in the grid's tone, as AppWindow::chromeTone) over the backdrop that
    // weakens its ink most: black under a light grid.
    std::uint32_t worstBackdrop(std::uint32_t gridBg, float alpha) {
      const Color grid = rgbHex(gridBg);
      const bool lightGrid = contrastRatio(grid, rgbHex(0x000000U)) >= contrastRatio(grid, rgbHex(0xFFFFFFU));
      Color translucent = grid;
      translucent.a = alpha;
      const Color& glass = colorForRole(panelMaterialRole(), lightGrid ? PaletteTone::Light : PaletteTone::Dark);
      return over(translucent, over(glass, lightGrid ? 0x000000U : 0xFFFFFFU));
    }

    void appendUtf8(std::string& out, std::uint32_t cp) {
      if (cp < 0x80) {
        out += static_cast<char>(cp);
      } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
      } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
      } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
      }
    }

  } // namespace

  TerminalView::TerminalView(Host host)
      : m_host(std::move(host)), m_session([this, alive = std::weak_ptr<bool>(m_alive)] {
          // IO thread: hop to the UI thread; the session latches until frame() takes the wake.
          DeferredCall::callLater([this, alive] {
            if (!alive.expired() && m_host.requestFrame) {
              m_host.requestFrame();
            }
          });
        }, [this, alive = std::weak_ptr<bool>(m_alive)](const CommandMark& mark) {
          // IO thread, under the terminal lock.
          DeferredCall::callLater([this, alive, mark] {
            if (!alive.expired()) {
              onMark(mark);
            }
          });
        }, [this, alive = std::weak_ptr<bool>(m_alive)] {
          DeferredCall::callLater([this, alive] {
            if (!alive.expired()) {
              m_session.bellHandled();
              onBell();
            }
          });
        }, [this, alive = std::weak_ptr<bool>(m_alive)](bool secret) {
          DeferredCall::callLater([this, alive, secret] {
            if (!alive.expired() && m_host.secretInput) {
              m_host.secretInput(secret);
            }
          });
        }, {.title = [this, alive = std::weak_ptr<bool>(m_alive)](std::string title) {
              DeferredCall::callLater([this, alive, title = std::move(title)]() mutable {
                if (!alive.expired() && m_host.titleChanged) {
                  m_host.titleChanged(std::move(title));
                }
              });
            },
            .clipboard = [alive = std::weak_ptr<bool>(m_alive), grant = m_clipboardGrant](std::string text, bool primary) {
              {
                // A read right after the program's own write, in the same output, must see it: the UI-thread refresh
                // comes too late.
                const std::scoped_lock lock(grant->mutex);
                if (grant->state == Osc52Grant::Allowed) {
                  (primary ? grant->primary : grant->clipboard) = text;
                }
              }
              DeferredCall::callLater([alive, text = std::move(text), primary]() mutable {
                TextClipboard* clipboard = Input::textClipboard();
                if (alive.expired() || clipboard == nullptr) {
                  return;
                }
                if (primary) {
                  clipboard->setPrimaryText(std::move(text));
                } else {
                  clipboard->setClipboardText(std::move(text));
                }
              });
            },
            .clipboardRead = [this, alive = std::weak_ptr<bool>(m_alive),
                              grant = m_clipboardGrant](bool primary) -> std::optional<std::string> {
              const std::scoped_lock lock(grant->mutex);
              if (grant->state == Osc52Grant::Allowed) {
                return primary ? grant->primary : grant->clipboard;
              }
              const Osc52Grant before = grant->state;
              grant->state = nextOsc52Grant(before, Osc52GrantEvent::Read);
              if (before != Osc52Grant::Undecided) {
                return std::nullopt;
              }
              kLog.debug("osc 52 read: asking");
              DeferredCall::callLater([this, alive, grant] {
                const auto decide = [grant](Osc52GrantEvent event) {
                  const std::scoped_lock decided(grant->mutex);
                  grant->state = nextOsc52Grant(grant->state, event);
                  kLog.debug("osc 52 read: {}", grant->state == Osc52Grant::Allowed ? "allowed" : "denied");
                };
                if (alive.expired() || !m_host.confirmClipboardRead) {
                  decide(Osc52GrantEvent::NoAsker);
                  return;
                }
                m_host.confirmClipboardRead([this, alive, decide](bool allow) {
                  decide(allow ? Osc52GrantEvent::Allow : Osc52GrantEvent::Deny);
                  if (allow && !alive.expired()) {
                    refreshClipboardCache();
                  }
                });
              });
              return std::nullopt;
            },
            .notify = [this, alive = std::weak_ptr<bool>(m_alive)](Notice notice) {
              DeferredCall::callLater([this, alive, notice = std::move(notice)] {
                if (!alive.expired()) {
                  programNotice(notice);
                }
              });
            },
            .closeNotice = [this, alive = std::weak_ptr<bool>(m_alive)](std::string key) {
              DeferredCall::callLater([this, alive, key = std::move(key)] {
                if (!alive.expired() && m_host.closeNotice) {
                  m_host.closeNotice(key);
                }
              });
            }}) {
    if (TextClipboard* clipboard = Input::textClipboard(); clipboard != nullptr) {
      m_clipboardChanged = clipboard->changed().connect([this] { refreshClipboardCache(); });
    }
    ghostty_render_state_new(nullptr, &m_state);
    ghostty_render_state_row_iterator_new(nullptr, &m_rows);
    ghostty_render_state_row_cells_new(nullptr, &m_cells);
    // One row below the viewport: a pixel scroll shows part of it.
    const GhosttyRenderStateOverscan overscan{.above = 0, .below = 1};
    ghostty_render_state_set(m_state, GHOSTTY_RENDER_STATE_OPT_OVERSCAN, &overscan);
    ghostty_key_encoder_new(nullptr, &m_encoder);
    ghostty_key_event_new(nullptr, &m_keyEvent);
    ghostty_mouse_encoder_new(nullptr, &m_mouseEncoder);
    ghostty_mouse_event_new(nullptr, &m_mouseEvent);
  }

  TerminalView::~TerminalView() {
    m_alive.reset();
    m_wordCopyTimer.stop();
    endDrag();
    if (std::holds_alternative<TerminalFind>(m_find)) {
      m_session.withTerminal([&](GhosttyTerminal) { m_find = FindClosed{}; });
    }
    if (m_textInput != nullptr) {
      m_textInput->clearFocusedClient(this);
    }
    if (const auto* shown = std::get_if<PreviewShown>(&m_preview); shown != nullptr && !shown->thumbPath.empty()) {
      m_host.thumbnails->release(shown->thumbPath, shown->thumbPx);
    }
    ghostty_mouse_event_free(m_mouseEvent);
    ghostty_mouse_encoder_free(m_mouseEncoder);
    ghostty_key_event_free(m_keyEvent);
    ghostty_key_encoder_free(m_encoder);
    ghostty_render_state_row_cells_free(m_cells);
    ghostty_render_state_row_iterator_free(m_rows);
    ghostty_render_state_free(m_state);
  }

  std::vector<std::string> terminalEnv() {
    // xterm-andromeda once the install step compiled its terminfo; a build run from the tree keeps xterm-256color.
    static const std::string terminfoDir = [] {
      const std::filesystem::path exe = sys::executablePath();
      // macOS ncurses names the letter directory in hex (78 for x).
      for (const std::filesystem::path& dir : {exe.empty() ? std::filesystem::path() : exe.parent_path().parent_path() / "Resources/terminfo",
                                              std::filesystem::path(ANDROMEDA_TERMINFO_DIR)}) {
        std::error_code ec;
        if (!dir.empty() && (std::filesystem::exists(dir / "x/xterm-andromeda", ec) || std::filesystem::exists(dir / "78/xterm-andromeda", ec))) {
          return dir.string();
        }
      }
      return std::string();
    }();
    std::vector<std::string> env = {!terminfoDir.empty() ? "TERM=xterm-andromeda" : "TERM=xterm-256color", "COLORTERM=truecolor",
                                    "TERM_PROGRAM=andromeda-terminal"};
    if (!terminfoDir.empty() && terminfoDir != "/usr/share/terminfo") {
      const char* dirs = std::getenv("TERMINFO_DIRS");
      env.push_back("TERMINFO_DIRS=" + terminfoDir + ":" + (dirs != nullptr ? dirs : ""));
    }
    return env;
  }

  bool TerminalView::start(std::vector<std::string> argv, std::string cwd, const std::vector<std::string>& extraEnv) {
    std::vector<std::string> env = terminalEnv();
    env.insert(env.end(), extraEnv.begin(), extraEnv.end());
    std::string program = argv.empty() ? std::string() : std::filesystem::path(argv.front()).filename().string();
    if (!m_session.spawn({.argv = std::move(argv), .cwd = std::move(cwd), .env = std::move(env)})) {
      return false;
    }
    m_program = std::move(program);
    applyTerminalSettings();
    return true;
  }

  bool TerminalView::reattach(std::uint64_t heldId) {
    if (!m_session.attach(heldId)) {
      return false;
    }
    m_program = m_session.leaderName();
    applyTerminalSettings();
    return true;
  }

  void TerminalView::restoreContext(const holder::SessionInfo& held) {
    updateCwd();
    if (m_cwd.empty() && !m_remote) {
      setCwd(held.cwd);
    }
    if (held.command == holder::CommandState::Running) {
      onMark({.kind = CommandMark::Kind::OutputStart, .exitCode = std::nullopt, .command = held.program});
    }
  }

  std::string gridFont(const Settings& settings, const themes::ThemeSpec& theme) {
    const auto* package = std::get_if<themes::ThemePackage>(&theme);
    const std::string& font = !settings.font.empty() || package == nullptr ? settings.font : package->font;
    return font.empty() ? std::string(Tokens::fontMono) : font + ", " + std::string(Tokens::fontMono);
  }

  float backgroundAlpha(const Settings& settings, const themes::ThemeSpec& theme) {
    // A theme scene: the window's tinted main pane is the grid background.
    if (themes::hasScene(theme)) {
      return 0.0F;
    }
    if (!glassContent(settings.material) || Style::reduceTransparency()) {
      return 1.0F;
    }
    return Style::glassTint(glass::Kind::Sheet, Tokens::componentTerminalGlassAlpha);
  }

  ColorSpec contentSurface(const Settings& settings, const themes::ThemeSpec& theme) {
    Color color = themes::themePalette(theme).view;
    color.a = backgroundAlpha(settings, theme);
    return fixedColorSpec(color);
  }

  float TerminalView::backgroundAlpha() const { return term::backgroundAlpha(m_settings, m_theme); }

  // From the current scheme, not m_background: the window reads this before build() refreshes the palette.
  ColorSpec TerminalView::surface() const { return contentSurface(m_settings, m_theme); }

  void TerminalView::setGridFont() {
    const std::string family = gridFont(m_settings, m_theme);
    const auto size = static_cast<float>(m_settings.fontSize);
    const float oldCellH = m_grid->cellHeight();
    const float within = oldCellH > 0.0F ? (m_scrollPx - static_cast<float>(m_viewRow) * oldCellH) / oldCellH : 0.0F;
    m_grid->setFont(family, size * m_uiScale, std::round(size * Tokens::typeMono.line / Tokens::typeMono.size) * m_uiScale,
                    m_deviceScale);
    // m_scrollPx is in pixels of the old cell height: keep the same row and part of a row in the new one.
    m_scrollPx = (static_cast<float>(m_viewRow) + within) * m_grid->cellHeight();
  }

  void TerminalView::placeGrid() {
    const float within = m_scrollPx - static_cast<float>(m_viewRow) * m_grid->cellHeight();
    setGridOrigin((kInset + padding()) * m_uiScale, (kTopInset + padding()) * m_uiScale - within);
  }

  void TerminalView::applyTerminalSettings() {
    applyPalette();
    m_session.withHistoryMutation([&](GhosttyTerminal t) {
      if (t == nullptr) {
        return;
      }
      const std::size_t scrollback = m_settings.scrollback == Scrollback::Unlimited
                                         ? SIZE_MAX
                                         : static_cast<std::size_t>(m_settings.scrollbackMb) * 1'000'000;
      ghostty_terminal_set(t, GHOSTTY_TERMINAL_OPT_SCROLLBACK_MAX_BYTES, &scrollback);
      GhosttyCursorStyle cursor = GHOSTTY_CURSOR_STYLE_BLOCK;
      switch (m_settings.cursor) {
      case CursorShape::Block: break;
      case CursorShape::Bar: cursor = GHOSTTY_CURSOR_STYLE_BAR; break;
      case CursorShape::Underline: cursor = GHOSTTY_CURSOR_STYLE_UNDERLINE; break;
      }
      ghostty_terminal_set(t, GHOSTTY_TERMINAL_OPT_DEFAULT_CURSOR_STYLE, &cursor);
      const bool blink = m_settings.cursorBlink;
      ghostty_terminal_set(t, GHOSTTY_TERMINAL_OPT_DEFAULT_CURSOR_BLINK, &blink);
      // DECSCUSR reset: the cursor takes the default now; a program that sets its own sets it again.
      constexpr std::string_view kResetCursor = "\x1b[0 q";
      ghostty_terminal_vt_write(t, reinterpret_cast<const std::uint8_t*>(kResetCursor.data()), kResetCursor.size());
    });
  }

  void TerminalView::applySettings(const Settings& settings, const themes::ThemeSpec& theme) {
    if (settings == m_settings && theme == m_theme) {
      return;
    }
    const bool font = settings.font != m_settings.font || settings.fontSize != m_settings.fontSize
                      || gridFont(settings, theme) != gridFont(m_settings, m_theme);
    const bool terminal = theme != m_theme || settings.cursor != m_settings.cursor
                          || settings.cursorBlink != m_settings.cursorBlink
                          || settings.scrollback != m_settings.scrollback || settings.scrollbackMb != m_settings.scrollbackMb;
    const bool material = settings.material != m_settings.material;
    const bool pad = settings.padding != m_settings.padding;
    const bool bold = settings.boldIsBright != m_settings.boldIsBright;
    m_settings = settings;
    m_theme = theme;
    if (terminal) {
      applyTerminalSettings();
      scheduleRedraw(Redraw::All);
    }
    if (material) {
      scheduleRedraw(Redraw::Dirty); // the refresh sets the grid background alpha
    }
    if (font && m_grid != nullptr) {
      setGridFont();
      placeGrid();
      setSize(m_width, m_height);
      scheduleRedraw(Redraw::All);
    }
    if (pad && m_grid != nullptr) {
      placeGrid();
      setSize(m_width, m_height);
      scheduleRedraw(Redraw::All);
    }
    if (bold) {
      scheduleRedraw(Redraw::All);
    }
  }

  void TerminalView::applyPalette() {
    const ThemePalette derived = themes::themePalette(m_theme);
    m_background = over(derived.view, 0);
    m_foreground = over(derived.label1, 0);
    m_faint = over(derived.label2, 0);
    m_selection = over(derived.selection, 0);
    m_cursorColor = over(derived.accent, 0);
    m_bandInks = {.path = derived.ansi[4], .label1 = derived.label1, .label2 = derived.label2, .accent = derived.accent};
    m_findHit = themes::roleColor(m_theme, ColorRole::TermFindHit);
    m_findHitCurrent = themes::roleColor(m_theme, ColorRole::TermFindHitCurrent);
    m_session.withTerminal([&](GhosttyTerminal t) {
      if (t == nullptr) {
        return;
      }
      GhosttyColorRgb palette[256]{};
      ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_COLOR_PALETTE_DEFAULT, palette);
      for (std::size_t i = 0; i < derived.ansi.size(); ++i) {
        palette[i] = unpack(over(derived.ansi[i], 0));
      }
      ghostty_terminal_set(t, GHOSTTY_TERMINAL_OPT_COLOR_PALETTE, palette);
      const GhosttyColorRgb fg = unpack(m_foreground);
      const GhosttyColorRgb bg = unpack(m_background);
      const GhosttyColorRgb cursor = unpack(m_cursorColor); // without it OSC 12 queries get no answer
      ghostty_terminal_set(t, GHOSTTY_TERMINAL_OPT_COLOR_FOREGROUND, &fg);
      ghostty_terminal_set(t, GHOSTTY_TERMINAL_OPT_COLOR_BACKGROUND, &bg);
      ghostty_terminal_set(t, GHOSTTY_TERMINAL_OPT_COLOR_CURSOR, &cursor);
    });
  }

  std::unique_ptr<Node> TerminalView::build(Renderer& renderer, float uiScale, float deviceScale, float width,
                                            float height) {
    m_uiScale = uiScale;
    m_deviceScale = deviceScale;
    m_pendingDeviceScale = deviceScale;
    // A rebuild follows every palette change (Appearance::apply), so the grid colours track the theme.
    applyPalette();
    auto grid = std::make_unique<TerminalGridNode>();
    m_grid = grid.get();
    m_pill = nullptr; // it lived in the old grid; the next frame() places one on this grid
    m_pillGrid.reset();
    m_pillStopped = false;
    m_grid->setAccessible({.role = AccessibleRole::Terminal, .name = "Terminal", .text = std::string()});
    setGridFont();
    m_images = std::make_unique<KittyImages>(*m_grid);
    m_renderer = &renderer;
    m_context = std::make_unique<ContextRow>(*m_grid);
    auto findLayer = std::make_unique<Node>();
    findLayer->setZIndex(TerminalGridNode::kBelowTextZ);
    m_findRing = static_cast<RectNode*>(findLayer->addChild(std::make_unique<RectNode>()));
    m_findRing->setVisible(false);
    m_findLayer = m_grid->addChild(std::move(findLayer));
    auto flash = std::make_unique<RectNode>();
    flash->setZIndex(TerminalGridNode::kBelowTextZ);
    flash->setOpacity(0.0F);
    flash->setVisible(false);
    if (m_bellAnim != 0 && m_area != nullptr && m_area->animationManager() != nullptr) {
      m_area->animationManager()->cancel(m_bellAnim);
    }
    m_bellAnim = 0;
    m_bellFlash = static_cast<RectNode*>(m_grid->addChild(std::move(flash)));
    m_linkAnchor = m_findLayer->addChild(std::make_unique<Node>());
    if (m_host.thumbnails != nullptr && m_thumbWake == nullptr) {
      // A finished decode only wakes the view: frame() uploads it with GL current.
      m_thumbWake = std::make_shared<ThumbnailService::Subscription>(m_host.thumbnails->subscribePendingUpload([this] {
        if (std::holds_alternative<PreviewShown>(m_preview) && m_host.requestFrame) {
          m_host.requestFrame();
        }
      }));
    }
    placeGrid();
    auto area = ui::inputArea({.out = &m_area,
                               .focusable = true,
                               .width = width,
                               .height = height,
                               .flexGrow = 1.0F,
                               .configure =
                                   [this](InputArea& a) {
                                     a.setCapturesAllKeys(true);
                                     a.setCapturesTab(true);
                                     a.setRetainsFocusOnPointerRelease(true);
                                     a.setTextInputClient(m_secureInput ? nullptr : this);
                                     a.setOnFocusGain([this] {
                                       m_areaFocused = true;
                                       updateFocus();
                                     });
                                     a.setOnFocusLoss([this] {
                                       m_areaFocused = false;
                                       flushWordCopy();
                                       m_clicks.reset();
                                       updateFocus();
                                       clearLink(); // Ctrl may come up in another window
                                       closeLinkLetters();
                                     });
                                     a.setOnLeave([this] { clearLink(); });
                                     a.setTooltipProvider([this] -> TooltipContent {
                                       if (const auto* shown = std::get_if<PreviewShown>(&m_preview)) {
                                         return shown->content;
                                       }
                                       return {};
                                     });
                                     a.setTooltipPlacement(TooltipPlacement::Below);
                                     a.setAcceptedButtons(InputArea::buttonMask({BTN_LEFT, BTN_MIDDLE, BTN_RIGHT}));
                                     a.setOnPress([this](const InputArea::PointerData& d) {
                                       pointerButton(d.button, d.localX, d.localY, d.pressed, d.time);
                                     });
                                     a.setOnEnter([this](const InputArea::PointerData& d) {
                                       if (m_host.pointerEntered) {
                                         m_host.pointerEntered();
                                       }
                                       pointerMotion(d.localX, d.localY);
                                     });
                                     a.setOnMotion(
                                         [this](const InputArea::PointerData& d) { pointerMotion(d.localX, d.localY); });
                                     a.setOnCancel([this] {
                                       releaseReportedButtons();
                                       flushWordCopy();
                                       m_clicks.reset();
                                       if (const auto* drag = std::get_if<DragSelecting>(&m_drag); drag != nullptr && drag->moved) {
                                         publishSelection();
                                       }
                                       endDrag();
                                     });
                                     a.setOnAxisHandler([this](const InputArea::PointerData& d) { return wheel(d); });
                                     a.setOnAxisStop([this](std::uint32_t axis) {
                                       if (axis != PointerAxis::Vertical) {
                                         return false;
                                       }
                                       if (m_scrollMotion == ScrollMotion::Finger) {
                                         settleScroll();
                                       }
                                       return true;
                                     });
                                   }},
                              std::move(grid));
    // The partial rows of a pixel scroll stay inside the view.
    area->setClipChildren(true);
    area->setTooltipAnchorNode(m_linkAnchor);
    auto bar = std::make_unique<Scrollbar>();
    m_scrollbar = bar.get();
    m_scrollState = {};
    m_scrollbar->setContentScale(uiScale);
    m_scrollbar->setOnScrollChanged([this](float offset) {
      const float cellH = m_grid->cellHeight();
      animateScroll(std::round(offset / cellH) * cellH, Tokens::springFollow, 0.0F, true);
    });
    area->addChild(std::move(bar));
    setSize(width, height);
    refresh(true);
    return area;
  }

  void TerminalView::setSize(float width, float height) {
    if (m_grid == nullptr || m_grid->cellWidth() <= 0.0F || m_grid->cellHeight() <= 0.0F) {
      return;
    }
    if (m_area != nullptr) {
      m_area->setSize(width, height);
    }
    m_grid->setSize(width, height);
    if (m_scrollbar != nullptr) {
      const float thickness = m_scrollbar->restThickness();
      m_scrollbar->setPosition(width - thickness, 0.0F);
      m_scrollbar->setSize(thickness, height);
      const float cellH = m_grid->cellHeight();
      m_scrollbar->update(static_cast<float>(m_scrollState.len) * cellH, static_cast<float>(m_scrollState.total) * cellH,
                          m_scrollPx);
    }
    m_width = width;
    m_height = height;
    placePill();
    const float inset = (kInset + padding()) * m_uiScale;
    const int cols = std::max(2, static_cast<int>((width - 2.0F * inset) / m_grid->cellWidth()));
    const int rows = std::max(1, static_cast<int>((height - (kTopInset + kBottomInset + 2.0F * padding()) * m_uiScale) / m_grid->cellHeight()));
    // Device px: images a program sizes from the cell size stay sharp at any scale.
    const std::array<std::uint16_t, 2> cellPx{static_cast<std::uint16_t>(std::lround(m_grid->cellWidth() * m_deviceScale)),
                                              static_cast<std::uint16_t>(std::lround(m_grid->cellHeight() * m_deviceScale))};
    if (cols == m_grid->columns() && rows == viewRows() && cellPx == m_cellPx) {
      return;
    }
    m_cellPx = cellPx;
    closeLinkLetters(); // the text wraps anew
    m_grid->setGridSize(cols, rows + 1);
    m_session.resize(static_cast<std::uint16_t>(cols), static_cast<std::uint16_t>(rows), cellPx[0], cellPx[1]);
    refresh(true);
  }

  void TerminalView::syncPill() {
    if (m_grid == nullptr || m_renderer == nullptr) {
      return;
    }
    // A session stopped for memory says so; a running one shows a size a viewer holds.
    const bool stopped = m_exitReported && m_session.outOfMemory().has_value();
    const std::optional<PtySession::ViewerGrid> viewer = stopped ? std::nullopt : m_session.viewerGrid();
    if (viewer == m_pillGrid && stopped == m_pillStopped) {
      return;
    }
    m_pillGrid = viewer;
    m_pillStopped = stopped;
    if (m_pill != nullptr) {
      m_grid->removeChild(m_pill);
      m_pill = nullptr;
    }
    if (!viewer && !stopped) {
      return;
    }
    const float s = m_uiScale;
    const float h = Tokens::sizeControlM * s;
    auto pill = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .paddingH = Tokens::spaceP12 * s,
                         .fill = colorSpecFromRole(ColorRole::SolidRegular), .radius = h / 2.0F,
                         .border = colorSpecFromRole(ColorRole::Stroke), .borderWidth = 0.5F * s, .height = h});
    pill->setZIndex(0); // above the text
    const auto add = [&](std::string glyph, ColorRole glyphColor, std::string text, std::string detail) {
      pill->addChild(ui::glyph({.glyph = std::move(glyph), .glyphSize = Tokens::sizeSymbol * s,
                                .color = colorSpecFromRole(glyphColor)}));
      pill->addChild(ui::label({.text = std::move(text), .fontSize = Tokens::typeFootnote.size * s,
                                .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1}));
      if (!detail.empty()) {
        pill->addChild(ui::label({.text = std::move(detail), .fontSize = Tokens::typeFootnote.size * s,
                                  .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1}));
      }
    };
    if (stopped) {
      const holder::OutOfMemory& oom = *m_session.outOfMemory();
      // oomd may not say how many processes it stopped (0), and the program name can be unknown.
      std::string detail = oom.program;
      if (oom.processes > 0) {
        const std::string count = i18n::trp("terminal.view.stopped-processes", static_cast<long>(oom.processes));
        detail = detail.empty() ? count : std::format("{} · {}", detail, count);
      }
      add("alert-triangle", ColorRole::Warning, i18n::tr("terminal.view.stopped-out-of-memory"), std::move(detail));
    } else {
      add("device-mobile", ColorRole::Label2, i18n::tr("terminal.view.sized-for-phone"),
          std::format("{} × {}", viewer->cols, viewer->rows));
    }
    // The grid does not arrange its children, and a layout request from the frame tick does not reach the window.
    m_pill = m_grid->addChild(std::move(pill));
    m_pill->layout(*m_renderer);
    placePill();
  }

  void TerminalView::placePill() {
    if (m_pill == nullptr) {
      return;
    }
    const float inset = Tokens::spaceP16 * m_uiScale;
    m_pill->setPosition(std::round(m_width - m_pill->width() - inset), std::round(m_height - m_pill->height() - inset));
  }

  void TerminalView::setDeviceScale(float deviceScale) {
    m_pendingDeviceScale = deviceScale;
    scheduleRedraw(Redraw::All);
  }

  void TerminalView::frame() {
    struct ApplyContext {
      TerminalView& view;
      ~ApplyContext() {
        if (view.m_context != nullptr && view.m_renderer != nullptr) {
          view.m_context->apply(*view.m_renderer);
        }
      }
    } applyContext{*this};
    syncPill();
    if (m_grid != nullptr) {
      commitAtlas();
      // The window measures the scene when it builds, after the settings reached this view.
      m_grid->setTextBacking(themes::hasScene(m_theme) && m_host.textBacking ? m_host.textBacking() : 0.0F);
    }
    // Output or a scroll can move the text under a shown link.
    if (m_link) {
      updateLink((modifiers() & KeyMod::Ctrl) != 0, true);
    }
    if (auto* shown = std::get_if<PreviewShown>(&m_preview);
        shown != nullptr && !shown->thumbPath.empty() && !shown->content.image.valid()) {
      if (TextureManager* textures = m_host.textures ? m_host.textures() : nullptr) {
        (void)m_host.thumbnails->uploadPending(*textures);
        if (const TextureHandle image = m_host.thumbnails->peek(shown->thumbPath, shown->thumbPx); image.valid()) {
          shown->content.image = image;
          if (m_area != nullptr) {
            m_area->requestTooltipRefresh();
          }
        }
      }
    }
    if (m_grid != nullptr && m_pendingDeviceScale != m_deviceScale) {
      m_deviceScale = m_pendingDeviceScale;
      setGridFont();
      placeGrid();
      setSize(m_width, m_height);
    }
    const Redraw redraw = std::exchange(m_redraw, Redraw::None);
    const bool woke = m_session.takeWake();
    if (woke) {
      noteCommandOutput();
      if (m_session.state() == SessionState::Exited && !m_exitReported) {
        m_exitReported = true;
        // A command still running died with the session.
        if (std::holds_alternative<CommandRunning>(m_command)) {
          m_command = CommandIdle{};
          m_quietTimer.stop();
          if (m_host.commandEnded) {
            m_host.commandEnded(std::nullopt);
          }
          syncContext();
        }
        syncPill();
        if (m_host.exited) {
          m_host.exited(m_session.exitStatus().value_or(0), m_session.outOfMemory().has_value());
        }
      }
    }
    // Keep the last complete frame, even on a UI-only redraw. A release or deadline wakes us again.
    if (m_session.renderHeld()) {
      m_redraw = std::max(m_redraw, redraw);
      return;
    }
    if (!woke && redraw == Redraw::None) {
      return;
    }
    if (woke && m_linkLetters && !m_linkLetters->links.empty()
        && !std::ranges::equal(linksOnScreen() | std::views::take(m_linkLetters->links.size()), m_linkLetters->links, {}, {},
                               &LinkLetter::link)) {
      closeLinkLetters(); // output moved the links from under their letters
    }
    refresh(redraw == Redraw::All);
  }

  void TerminalView::refresh(bool all) {
    if (m_grid == nullptr) {
      return;
    }
    GhosttyTerminalScrollbar scroll{};
    GhosttyMouseShape programShape = m_programShape;
    auto* find = std::get_if<TerminalFind>(&m_find);
    const auto findHits = find != nullptr ? find->hits() : std::vector<FindHit>{};
    const auto findCurrent = find != nullptr ? find->current() : std::nullopt;
    bool findChanged = false;
    const bool updated = m_session.withTerminal([&](GhosttyTerminal t) {
      if (t == nullptr) {
        return false;
      }
      // Before the render state: selecting the first match can scroll the viewport.
      if (find != nullptr) {
        findChanged = find->read(t);
      }
      if (ghostty_render_state_begin_update(m_state, t) != GHOSTTY_SUCCESS) {
        return false;
      }
      ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_SCROLLBAR, &scroll);
      ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_MOUSE_SHAPE, &programShape);
      return true;
    });
    if (updated && programShape != m_programShape) {
      m_programShape = programShape; // OSC 22
      updatePointerShape();
    }
    if (!updated || ghostty_render_state_end_update(m_state) != GHOSTTY_SUCCESS) {
      m_shown.clear(); // "moved" is relative to this update, whose rows do not reach the grid
      return;
    }
    if (find != nullptr) {
      GhosttyRenderStateDirty dirty = GHOSTTY_RENDER_STATE_DIRTY_FALSE;
      ghostty_render_state_get(m_state, GHOSTTY_RENDER_STATE_DATA_DIRTY, &dirty);
      // Rescanning the whole screen text is costly: a changing screen is rescanned at most every kFindRescan.
      if ((dirty != GHOSTTY_RENDER_STATE_DIRTY_FALSE || find->needsTextRetry())
          && find->scansText() && !m_findRescan.active()) {
        m_findRescan.start(kFindRescan, [this] {
          if (auto* f = std::get_if<TerminalFind>(&m_find)) {
            m_session.withTerminal([&](GhosttyTerminal) { f->contentChanged(); });
            scheduleRedraw(Redraw::All);
          }
        });
      }
      // Bounded progress off the lock; the next frame feeds the search again until it completes.
      if (find->tick(std::chrono::milliseconds(2))) {
        scheduleRedraw(Redraw::Dirty);
      }
      if (findChanged) {
        m_marksDirty = true;
        if (m_host.findChanged) {
          m_host.findChanged(find->total(), find->index() ? std::optional<std::size_t>(*find->index() + 1) : std::nullopt,
                             find->error());
        }
      }
      if (find->hits() != findHits || find->current() != findCurrent) {
        all = true;
      }
      const auto& cur = find->current();
      m_findRing->setVisible(cur.has_value() && cur->start.y == cur->end.y);
      if (cur && cur->start.y == cur->end.y) {
        const float cw = m_grid->cellWidth();
        const float ch = m_grid->cellHeight();
        const float ring = Tokens::componentTerminalFindRing * m_uiScale;
        m_findRing->setStyle(RoundedRectStyle{.fill = Color{0.0F, 0.0F, 0.0F, 0.0F},
                                              .border = colorForRole(ColorRole::TermFindRing),
                                              .radius = Radii(Style::scaledRadius(Tokens::componentTerminalFindHitRadius, m_uiScale) + ring),
                                              .borderWidth = ring});
        m_findRing->setPosition(static_cast<float>(cur->start.x) * cw - ring, static_cast<float>(cur->start.y) * ch - ring);
        m_findRing->setFrameSize(static_cast<float>(cur->end.x - cur->start.x + 1) * cw + 2.0F * ring, ch + 2.0F * ring);
      }
    } else if (m_findRing != nullptr) {
      m_findRing->setVisible(false);
    }
    if (!m_images->sync(m_state, m_session, m_host.textures, m_grid->cellWidth(),
                        m_grid->cellHeight(), m_deviceScale)) {
      scheduleRedraw(Redraw::Dirty);
    }
    if (scroll.offset != m_viewRow) {
      // Ghostty moved the viewport (output at the bottom, a jump to the bottom, pruned history): back to a whole row.
      stopScrollAnimation();
      m_viewRow = scroll.offset;
      m_scrollPx = static_cast<float>(scroll.offset) * m_grid->cellHeight();
      placeGrid();
    }
    if (m_scrollbar != nullptr
        && (scroll.total != m_scrollState.total || scroll.offset != m_scrollState.offset
            || scroll.len != m_scrollState.len)) {
      m_scrollState = scroll;
      const float cellH = m_grid->cellHeight();
      m_scrollbar->update(static_cast<float>(scroll.len) * cellH, static_cast<float>(scroll.total) * cellH, m_scrollPx);
      m_marksDirty = true;
    }
    if (find == nullptr && m_scrollbar != nullptr) {
      // A full scrollback moves every prompt up a row while total, offset and len stay the same.
      const auto key = m_session.withCommands([](GhosttyTerminal, const CommandIndex& index) {
        const auto& e = index.entries();
        return CommandMarksKey{e.size(), e.empty() ? std::nullopt : CommandIndex::row(e.front().prompt.get(), GHOSTTY_POINT_TAG_SCREEN)};
      });
      m_marksDirty = m_marksDirty || key != std::exchange(m_commandMarksKey, key);
    }
    if (std::exchange(m_marksDirty, false)) {
      updateMarks();
    }
    // The context pills change with the commands, the viewport, or the text of a prompt row in view.
    bool contextStale = all || contextKey() != m_contextKey;
    GhosttyRenderStateColors colors{};
    colors.size = sizeof(colors);
    ghostty_render_state_get(m_state, GHOSTTY_RENDER_STATE_DATA_COLORS, &colors);
    const std::uint32_t defaultFg = pack(colors.foreground);
    const std::uint32_t defaultBg = pack(colors.background);
    m_grid->setBackground(defaultBg);
    // A theme scene: the window's tinted main pane is the grid background.
    const float gridAlpha = backgroundAlpha();
    m_grid->setBackgroundAlpha(gridAlpha);
    // Every ink but joinsCells keeps 4.5:1 (faint 3:1) over what its cell shows, so 24-bit colours made for another tone stay legible.
    // A scene is not known here: its own palette is derived for its plane.
    const std::uint32_t backdrop = gridAlpha <= 0.0F ? defaultBg : worstBackdrop(defaultBg, gridAlpha);
    bool visible = false;
    bool inViewport = false;
    std::uint16_t cx = 0;
    std::uint16_t cy = 0;
    ghostty_render_state_get(m_state, GHOSTTY_RENDER_STATE_DATA_CURSOR_VISIBLE, &visible);
    ghostty_render_state_get(m_state, GHOSTTY_RENDER_STATE_DATA_CURSOR_VIEWPORT_HAS_VALUE, &inViewport);
    if (inViewport) {
      ghostty_render_state_get(m_state, GHOSTTY_RENDER_STATE_DATA_CURSOR_VIEWPORT_X, &cx);
      ghostty_render_state_get(m_state, GHOSTTY_RENDER_STATE_DATA_CURSOR_VIEWPORT_Y, &cy);
    }
    // The preedit row must be redrawn when the cursor moves or the preedit changes.
    all = all || !m_preedit.empty();
    int preeditWidth = 0;

    // The command lines in view; a line still being typed runs to the end of the screen.
    const std::uint64_t top = m_viewRow;
    const auto spans = m_session.withCommands([&](GhosttyTerminal t, const CommandIndex& commands) {
      std::vector<CommandSpan> out;
      GhosttyTerminalScreen screen = GHOSTTY_TERMINAL_SCREEN_PRIMARY;
      if (t == nullptr || ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_ACTIVE_SCREEN, &screen) != GHOSTTY_SUCCESS
          || screen != GHOSTTY_TERMINAL_SCREEN_PRIMARY) {
        return out; // the refs live on the primary screen
      }
      const auto& entries = commands.entries();
      for (auto it = entries.rbegin(); it != entries.rend(); ++it) {
        GhosttyPointCoordinate from{};
        if (it->input == nullptr
            || ghostty_tracked_grid_ref_point(it->input.get(), GHOSTTY_POINT_TAG_SCREEN, &from) != GHOSTTY_SUCCESS) {
          continue;
        }
        GhosttyPointCoordinate to{.x = 0, .y = std::numeric_limits<std::uint32_t>::max()};
        if (it->output != nullptr
            && ghostty_tracked_grid_ref_point(it->output.get(), GHOSTTY_POINT_TAG_SCREEN, &to) != GHOSTTY_SUCCESS) {
          continue;
        }
        if (to.y < top) {
          break;
        }
        out.push_back({from.y, from.x, to.y, to.x});
      }
      return out;
    });

    if (const auto rows = static_cast<std::size_t>(m_grid->rows()); all || m_shown.size() != rows) {
      m_shown.assign(rows, {});
    }
    const bool moves = !all && find == nullptr && !m_link && moveShownRows(spans);
    ghostty_render_state_get(m_state, GHOSTTY_RENDER_STATE_DATA_ROW_ITERATOR, &m_rows);
    std::uint16_t index = 0;
    std::uint16_t y = 0;
    auto nextRow = [&] {
      if (!all) {
        return ghostty_render_state_row_iterator_next_dirty(m_rows, &y);
      }
      if (!ghostty_render_state_row_iterator_next(m_rows)) {
        return false;
      }
      y = index++;
      return true;
    };
    const bool clean = false;
    while (nextRow()) {
      contextStale = contextStale || std::ranges::contains(m_contextRows, y);
      if (moves && y < m_from.size() && m_from[y] >= 0) {
        ghostty_render_state_row_set(m_rows, GHOSTTY_RENDER_STATE_ROW_OPT_DIRTY, &clean);
        continue;
      }
      ShownRow shown;
      ghostty_render_state_row_get(m_rows, GHOSTTY_RENDER_STATE_ROW_DATA_ID, &shown.id);
      ghostty_render_state_row_get(m_rows, GHOSTTY_RENDER_STATE_ROW_DATA_CELLS, &m_cells);
      GhosttyCellsView raws{};
      ghostty_render_state_row_get(m_rows, GHOSTTY_RENDER_STATE_ROW_DATA_CELLS_RAW, &raws);
      auto selected = GHOSTTY_INIT_SIZED(GhosttyRenderStateRowSelection);
      const bool rowSelected =
          ghostty_render_state_row_get(m_rows, GHOSTTY_RENDER_STATE_ROW_DATA_SELECTION, &selected) == GHOSTTY_SUCCESS;
      const bool plain = find == nullptr && !rowSelected;
      shown.movable = plain;
      m_rowBuffer.clear();
      bool linked = false;
      // What a style comes to; a run of cells shares one.
      struct Look {
        GhosttyStyleId id = 0;
        std::uint32_t fg = 0;
        std::uint32_t bg = 0;
        bool hasBg = false;
        TerminalCell cell; // its flags, underline and decoration
        GhosttyStyleFlags flags = 0;
      };
      std::optional<Look> look; // a style id counts within one page only, so no longer than a row
      const auto lookAt = [&](std::uint16_t x, GhosttyStyleId id) {
        Look out{.id = id, .fg = defaultFg, .bg = defaultBg};
        ghostty_render_state_row_cells_select(m_cells, x);
        GhosttyStyle style{};
        ghostty_render_state_row_cells_get(m_cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_STYLE, &style);
        out.flags = style.flags;
        GhosttyColorRgb rgb{};
        if (ghostty_render_state_row_cells_get(m_cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_FG_COLOR, &rgb)
            == GHOSTTY_SUCCESS) {
          out.fg = pack(rgb);
        }
        if (m_settings.boldIsBright && (out.flags & GHOSTTY_STYLE_FLAG_BOLD) != 0
            && style.fg_color.tag == GHOSTTY_STYLE_COLOR_PALETTE && style.fg_color.value.palette < 8) {
          out.fg = pack(colors.palette[style.fg_color.value.palette + 8]);
        }
        if (ghostty_render_state_row_cells_get(m_cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_BG_COLOR, &rgb)
            == GHOSTTY_SUCCESS) {
          out.bg = pack(rgb);
          out.hasBg = true;
        }
        if ((out.flags & GHOSTTY_STYLE_FLAG_INVERSE) != 0) {
          std::swap(out.fg, out.bg);
          out.hasBg = true;
        }
        if ((out.flags & GHOSTTY_STYLE_FLAG_FAINT) != 0) {
          out.fg = out.fg == defaultFg ? m_faint : mix(out.fg, out.bg, 0.4F);
        }
        out.cell.flags = static_cast<std::uint16_t>(
            ((out.flags & GHOSTTY_STYLE_FLAG_BOLD) != 0 ? TerminalCell::Bold : 0)
            | ((out.flags & GHOSTTY_STYLE_FLAG_ITALIC) != 0 ? TerminalCell::Italic : 0)
            | (GHOSTTY_STYLE_UNDERLINE(style) != 0 ? TerminalCell::Underline : 0)
            | ((out.flags & GHOSTTY_STYLE_FLAG_STRIKETHROUGH) != 0 ? TerminalCell::Strikethrough : 0)
            | ((out.flags & GHOSTTY_STYLE_FLAG_OVERLINE) != 0 ? TerminalCell::Overline : 0));
        switch (GHOSTTY_STYLE_UNDERLINE(style)) {
          case GHOSTTY_SGR_UNDERLINE_DOUBLE: out.cell.underline = TerminalCell::UnderlineStyle::Double; break;
          case GHOSTTY_SGR_UNDERLINE_CURLY: out.cell.underline = TerminalCell::UnderlineStyle::Curly; break;
          case GHOSTTY_SGR_UNDERLINE_DOTTED: out.cell.underline = TerminalCell::UnderlineStyle::Dotted; break;
          case GHOSTTY_SGR_UNDERLINE_DASHED: out.cell.underline = TerminalCell::UnderlineStyle::Dashed; break;
          default: break;
        }
        if (style.underline_color.tag != GHOSTTY_STYLE_COLOR_NONE) {
          out.cell.decoration = pack(style.underline_color.tag == GHOSTTY_STYLE_COLOR_RGB
                                         ? style.underline_color.value.rgb
                                         : colors.palette[style.underline_color.value.palette]);
          out.cell.flags |= TerminalCell::DecorationColor;
        }
        return out;
      };
      for (std::size_t x = 0; x < raws.len; ++x) {
        const GhosttyCell raw = raws.ptr[x];
        if (plain && x > 0 && raw == raws.ptr[x - 1]) {
          m_rowBuffer.push_back(m_rowBuffer.back());
          continue;
        }
        GhosttyCellContentTag content = GHOSTTY_CELL_CONTENT_CODEPOINT;
        GhosttyStyleId id = 0;
        ghostty_cell_get(raw, GHOSTTY_CELL_DATA_CONTENT_TAG, &content);
        ghostty_cell_get(raw, GHOSTTY_CELL_DATA_STYLE_ID, &id);
        // A cell without text can carry its background itself.
        const bool styled = content == GHOSTTY_CELL_CONTENT_CODEPOINT || content == GHOSTTY_CELL_CONTENT_CODEPOINT_GRAPHEME;
        if (!look || !styled || look->id != id) {
          look = lookAt(static_cast<std::uint16_t>(x), id);
        }
        TerminalCell cell = look->cell;
        std::uint32_t codepoint = 0;
        ghostty_cell_get(raw, GHOSTTY_CELL_DATA_CODEPOINT, &codepoint);
        const std::uint32_t fg = look->fg;
        std::uint32_t bg = look->bg;
        bool hasBg = look->hasBg;
        const bool faint = (look->flags & GHOSTTY_STYLE_FLAG_FAINT) != 0;
        if ((look->flags & GHOSTTY_STYLE_FLAG_INVISIBLE) != 0) {
          codepoint = 0;
        }
        if ((look->flags & GHOSTTY_STYLE_FLAG_BLINK) != 0) {
          shown.blinks = true;
          codepoint = m_textBlink == TextBlink::Hidden ? 0 : codepoint;
        }
        if (!styled) {
          look.reset();
        }
        if (bool current = false; find != nullptr && find->hitAt(y, static_cast<std::uint16_t>(x), current)) {
          bg = over(current ? m_findHitCurrent : m_findHit, bg);
          hasBg = true;
        }
        if (rowSelected && x >= selected.start_x && x <= selected.end_x) {
          bg = m_selection;
          hasBg = true;
        }
        cell.fg = joinsCells(codepoint) ? fg : legible(fg, hasBg ? bg : backdrop, faint);
        cell.bg = bg;
        cell.flags |= hasBg ? TerminalCell::Background : 0;
        GhosttyCellWide wide = GHOSTTY_CELL_WIDE_NARROW;
        ghostty_cell_get(raw, GHOSTTY_CELL_DATA_WIDE, &wide);
        if (wide == GHOSTTY_CELL_WIDE_WIDE) {
          cell.flags |= TerminalCell::Wide;
        } else if (wide != GHOSTTY_CELL_WIDE_NARROW) {
          codepoint = 0;
        }
        bool link = false;
        ghostty_cell_get(raw, GHOSTTY_CELL_DATA_HAS_HYPERLINK, &link);
        if (link) {
          cell.flags |= TerminalCell::Sized; // a candidate; markSizedRuns keeps it only for an OSC 66 link
          linked = true;
        }
        cell.codepoint = codepoint;
        m_rowBuffer.push_back(cell);
      }
      if (linked) {
        markSizedRuns(y);
        shown.movable = false; // the terminal may be ahead of the render state: read again
      }
      for (const CommandSpan& span : spans) {
        const auto [from, to] = span.columns(top + y);
        if (from == to) {
          continue;
        }
        shown.movable = shown.movable && shown.commandFrom == shown.commandTo;
        shown.commandFrom = from;
        shown.commandTo = to;
        for (std::size_t x = from; x < std::min<std::size_t>(to, m_rowBuffer.size()); ++x) {
          m_rowBuffer[x].flags |= TerminalCell::Command;
        }
      }
      const auto underline = [&](const HoverLink& link) {
        for (const RowSpan& span : link.spans) {
          if (span.row != static_cast<int>(y)) {
            continue;
          }
          shown.movable = false;
          for (int x = span.start; x < std::min<int>(span.end, static_cast<int>(m_rowBuffer.size())); ++x) {
            m_rowBuffer[static_cast<std::size_t>(x)].flags |= TerminalCell::Underline;
          }
        }
      };
      if (m_link) {
        underline(*m_link);
      }
      if (m_linkLetters) {
        for (const LinkLetter& letter : m_linkLetters->links) {
          underline(letter.link);
        }
      }
      if (inViewport && y == cy && !m_preedit.empty()) {
        preeditWidth = overlayPreedit(cx, defaultFg, defaultBg);
        shown.movable = false;
      }
      m_grid->setRow(y, m_rowBuffer);
      if (y < m_shown.size()) {
        m_shown[y] = shown;
      }
      ghostty_render_state_row_set(m_rows, GHOSTTY_RENDER_STATE_ROW_OPT_DIRTY, &clean);
    }
    const GhosttyRenderStateDirty none = GHOSTTY_RENDER_STATE_DIRTY_FALSE;
    ghostty_render_state_set(m_state, GHOSTTY_RENDER_STATE_OPT_DIRTY, &none);
    if (contextStale) {
      syncContext();
    }
    GhosttyRenderStateOverscan captured{};
    ghostty_render_state_get(m_state, GHOSTTY_RENDER_STATE_DATA_OVERSCAN, &captured);
    if (captured.below == 0) {
      m_grid->setRow(viewRows(), {});
      m_shown.back() = {};
    }

    if (inViewport && (cx != m_cursorCell.x || cy != m_cursorCell.y)) {
      m_cursorCell = {.x = cx, .y = cy};
      if (m_textInput != nullptr) {
        m_textInput->notifyClientStateChanged(this, TextInputChangeCause::Other);
      }
    }
    bool blinking = false;
    ghostty_render_state_get(m_state, GHOSTTY_RENDER_STATE_DATA_CURSOR_BLINKING, &blinking);
    updateBlink(visible && inViewport && blinking && m_focused);
    m_cursor.reset();
    if (visible && inViewport) {
      bool wideTail = false;
      GhosttyCursorStyle visual = GHOSTTY_CURSOR_STYLE_BLOCK;
      ghostty_render_state_get(m_state, GHOSTTY_RENDER_STATE_DATA_CURSOR_VIEWPORT_WIDE_TAIL, &wideTail);
      ghostty_render_state_get(m_state, GHOSTTY_RENDER_STATE_DATA_CURSOR_VISUAL_STYLE, &visual);
      TerminalCursorStyle shape = TerminalCursorStyle::Block;
      switch (visual) {
      case GHOSTTY_CURSOR_STYLE_BAR: shape = TerminalCursorStyle::Bar; break;
      case GHOSTTY_CURSOR_STYLE_UNDERLINE: shape = TerminalCursorStyle::Underline; break;
      case GHOSTTY_CURSOR_STYLE_BLOCK_HOLLOW: shape = TerminalCursorStyle::HollowBlock; break;
      default: break;
      }
      m_cursor = TerminalCursor{
          .column = std::min((wideTail && cx > 0 ? cx - 1 : cx) + preeditWidth, m_grid->columns() - 1),
          .row = cy,
          .style = m_focused ? shape : TerminalCursorStyle::HollowBlock,
          .color = colors.cursor_has_value ? pack(colors.cursor) : m_cursorColor,
          .textColor = defaultBg,
      };
    }
    m_grid->setCursor(m_blink == Blink::Hidden ? std::nullopt : m_cursor);
    if (a11y::active()) {
      m_grid->syncAccessibleText(viewRows(), m_cursor);
    }
    updateTextBlink();
    commitAtlas();
  }

  std::pair<std::uint32_t, std::uint32_t> TerminalView::CommandSpan::columns(std::uint64_t row) const {
    if (row < y0 || row > y1) {
      return {0, 0};
    }
    const auto from = static_cast<std::uint32_t>(row == y0 ? x0 : 0);
    const auto to = row == y1 ? static_cast<std::uint32_t>(x1) : std::numeric_limits<std::uint32_t>::max();
    return from < to ? std::pair(from, to) : std::pair(0U, 0U);
  }

  bool TerminalView::moveShownRows(std::span<const CommandSpan> commands) {
    m_from.resize(m_shown.size());
    std::iota(m_from.begin(), m_from.end(), 0);
    bool any = false;
    std::size_t next = 0; // rows move together: the one after the last found row comes first
    std::uint16_t y = 0;
    ghostty_render_state_get(m_state, GHOSTTY_RENDER_STATE_DATA_ROW_ITERATOR, &m_rows);
    while (ghostty_render_state_row_iterator_next_dirty(m_rows, &y) && y < m_shown.size()) {
      m_from[y] = -1;
      bool moved = false;
      GhosttyRenderStateRowId id{};
      auto selected = GHOSTTY_INIT_SIZED(GhosttyRenderStateRowSelection);
      ghostty_render_state_row_get(m_rows, GHOSTTY_RENDER_STATE_ROW_DATA_MOVED, &moved);
      ghostty_render_state_row_get(m_rows, GHOSTTY_RENDER_STATE_ROW_DATA_ID, &id);
      if (!moved
          || ghostty_render_state_row_get(m_rows, GHOSTTY_RENDER_STATE_ROW_DATA_SELECTION, &selected) == GHOSTTY_SUCCESS) {
        continue;
      }
      std::pair<std::uint32_t, std::uint32_t> command;
      for (const CommandSpan& span : commands) {
        if (const auto columns = span.columns(m_viewRow + y); columns.first != columns.second) {
          command = columns;
        }
      }
      for (std::size_t n = 0; n < m_shown.size(); ++n) {
        const std::size_t old = (next + n) % m_shown.size();
        const ShownRow& row = m_shown[old];
        if (row.id.bits[0] != id.bits[0] || row.id.bits[1] != id.bits[1]) {
          continue;
        }
        if (row.movable && std::pair(row.commandFrom, row.commandTo) == command) {
          m_from[y] = static_cast<int>(old);
          any = true;
        }
        next = old + 1;
        break;
      }
    }
    if (!any) {
      return false;
    }
    m_grid->moveRows(m_from);
    std::vector<ShownRow> shown(m_shown.size());
    for (std::size_t row = 0; row < shown.size(); ++row) {
      if (m_from[row] >= 0) {
        shown[row] = m_shown[static_cast<std::size_t>(m_from[row])];
      }
    }
    m_shown = std::move(shown);
    return true;
  }

  std::uint32_t TerminalView::legible(std::uint32_t fg, std::uint32_t bg, bool faint) {
    if (fg == bg) { // hidden on purpose
      return fg;
    }
    Ink& ink = m_inks[((fg * 0x9E3779B1U) ^ (bg * 0x85EBCA77U) ^ (faint ? 0x5BD1E995U : 0U)) >> 24];
    if (ink.fg != fg || ink.bg != bg || ink.faint != faint) {
      ink = Ink{fg, bg, faint, over(ensureContrast(rgbHex(fg), rgbHex(bg), faint ? 3.0 : 4.5), 0)};
    }
    return ink.out;
  }

  void TerminalView::updateTextBlink() {
    if (std::ranges::none_of(m_shown, &ShownRow::blinks)) {
      m_textBlinkTimer.stop();
      m_textBlink = TextBlink::Off;
      return;
    }
    if (m_textBlink == TextBlink::Off) {
      m_textBlink = TextBlink::Shown;
    }
    if (!m_textBlinkTimer.active()) {
      m_textBlinkTimer.start(std::chrono::milliseconds(static_cast<int>(Tokens::motionCaretBlinkMs)), [this] {
        m_textBlink = m_textBlink == TextBlink::Shown ? TextBlink::Hidden : TextBlink::Shown;
        scheduleRedraw(Redraw::All);
      });
    }
  }

  void TerminalView::commitAtlas() {
    if (!m_grid->commitPending()) {
      return;
    }
    if (TextureManager* textures = m_host.textures ? m_host.textures() : nullptr) {
      m_grid->commit(*textures);
      if (!m_grid->uploadFailed()) {
        m_atlasRetryDelay = kFirstAtlasRetryDelay;
        m_atlasRetryTimer.stop();
      } else if (m_host.requestFrame) {
        // The driver refused the glyphs, as it does when memory is short; nothing else sends them again.
        constexpr std::chrono::milliseconds kLongestRetryDelay{5000};
        m_atlasRetryTimer.start(m_atlasRetryDelay, [this] { m_host.requestFrame(); });
        m_atlasRetryDelay = std::min(m_atlasRetryDelay * 2, kLongestRetryDelay);
      }
    } else if (m_host.requestFrame) {
      m_host.requestFrame(); // the frame tick runs after GL attaches and before the frame renders
    }
  }

  bool TerminalView::runAction(Action action) {
    switch (action) {
      case Action::ScrollPageUp: scrollPage(-1); return true;
      case Action::ScrollPageDown: scrollPage(1); return true;
      case Action::PreviousPrompt: jumpPrompt(-1); return true;
      case Action::NextPrompt: jumpPrompt(1); return true;
      case Action::CopyLastOutput: copyLastOutput(); return true;
      case Action::Copy: copySelection(); return true;
      case Action::Paste: paste(); return true;
      case Action::SelectAll: selectAll(); return true;
      case Action::ClearScrollback: clearScrollback(); return true;
      case Action::ResetTerminal: resetTerminal(); return true;
      case Action::OpenLinks: toggleLinkLetters(); return true;
      default: return false;
    }
  }

  bool TerminalView::key(const KeyboardEvent& event) {
    if (event.preedit) {
      return false;
    }
    if (event.pressed) {
      restartBlink();
      if (m_linkLetters && linkLetterKey(event)) {
        return true;
      }
    }
    if (event.key == KEY_LEFTCTRL || event.key == KEY_RIGHTCTRL) {
      updateLink(event.pressed);
    }
    if (!event.pressed) {
      if (m_keysDown.erase(event.key) == 0) {
        return false;
      }
    } else {
      const std::uint32_t mods = event.modifiers & (KeyMod::Ctrl | KeyMod::Alt | KeyMod::Shift | KeyMod::Super);
      const bool windowChord = (mods & KeyMod::Super) != 0
                               || ((mods & (KeyMod::Ctrl | KeyMod::Shift)) == (KeyMod::Ctrl | KeyMod::Shift)
                                   && event.unshifted >= 0x20 && event.unshifted < 0x7f);
      if (runAction(m_settings.keys.match(event.sym, event.unshifted, event.modifiers).value_or(Action::Count))) {
        return true;
      }
      if (windowChord) {
        return false;
      }
      m_keysDown.insert(event.key);
    }

    const GhosttyMods mods = ghosttyMods(event.modifiers);
    // Text excludes C0 controls and DEL: the encoder builds those from the key and mods.
    const bool text = event.utf32 >= 0x20 && event.utf32 != 0x7f && !(event.utf32 >= 0xE000 && event.utf32 < 0xF900);
    std::string utf8;
    if (text) {
      appendUtf8(utf8, event.utf32);
    }
    ghostty_key_event_set_action(m_keyEvent, !event.pressed ? GHOSTTY_KEY_ACTION_RELEASE
                                             : event.repeat ? GHOSTTY_KEY_ACTION_REPEAT
                                                            : GHOSTTY_KEY_ACTION_PRESS);
    ghostty_key_event_set_key(m_keyEvent, ghosttyKey(event.key, event.sym, event.unshifted));
    ghostty_key_event_set_mods(m_keyEvent, mods);
    // xkb used Shift to pick the text ("A", "!"), so the encoder must not add it again.
    ghostty_key_event_set_consumed_mods(m_keyEvent, text ? static_cast<GhosttyMods>(mods & GHOSTTY_MODS_SHIFT) : 0);
    ghostty_key_event_set_utf8(m_keyEvent, {reinterpret_cast<const std::uint8_t*>(utf8.data()), utf8.size()});
    ghostty_key_event_set_unshifted_codepoint(m_keyEvent, event.unshifted);

    m_session.withTerminal([&](GhosttyTerminal t) {
      if (t != nullptr) {
        ghostty_key_encoder_set_from_terminal(m_encoder, t);
      }
    });
    const bool altPrefix = true;
    ghostty_key_encoder_set(m_encoder, GHOSTTY_KEY_ENCODER_OPT_ALT_ESC_PREFIX, &altPrefix);
    std::uint8_t buf[128];
    std::size_t written = 0;
    if (ghostty_key_encoder_encode(m_encoder, m_keyEvent, buf, sizeof(buf), &written) == GHOSTTY_SUCCESS && written > 0) {
      scrollToBottom();
      m_session.write({buf, written});
    }
    return true;
  }

  void TerminalView::refreshClipboardCache() {
    TextClipboard* clipboard = Input::textClipboard();
    const std::scoped_lock lock(m_clipboardGrant->mutex);
    if (clipboard == nullptr || m_clipboardGrant->state != Osc52Grant::Allowed) {
      return;
    }
    m_clipboardGrant->clipboard = clipboard->clipboardText().value_or("");
    m_clipboardGrant->primary = clipboard->primaryText().value_or("");
  }

  void TerminalView::setWindowActive(bool active) {
    if (active && !m_windowActive) {
      refreshClipboardCache();
    }
    m_windowActive = active;
    updateFocus();
  }

  void TerminalView::onBell() {
    // A stream of BEL (cat of a binary file) rings once: it neither floods the compositor nor flickers.
    const auto now = std::chrono::steady_clock::now();
    if (now - m_lastBell < std::chrono::milliseconds(static_cast<int>(Tokens::componentTerminalBellIntervalMs))) {
      return;
    }
    m_lastBell = now;
    if (m_settings.bell != Bell::Off && m_host.bellRang) {
      m_host.bellRang();
    }
    switch (m_settings.bell) {
    case Bell::Off: return;
    case Bell::Sound:
      if (m_host.playBell) {
        m_host.playBell();
      }
      return;
    case Bell::Flash: break;
    }
    AnimationManager* animations = m_area != nullptr ? m_area->animationManager() : nullptr;
    if (m_bellFlash == nullptr || animations == nullptr) {
      return;
    }
    if (m_bellAnim != 0) {
      animations->cancel(m_bellAnim);
    }
    // D-SPEC comfort rule: a 1 px label_2 underline of the title band for one fade cycle, never a flash.
    m_bellFlash->setStyle(RoundedRectStyle{.fill = themes::roleColor(m_theme, ColorRole::Label2)});
    m_bellFlash->setPosition(0.0F, 0.0F);
    m_bellFlash->setFrameSize(m_width, Style::borderWidth * m_uiScale);
    m_bellFlash->setVisible(true);
    m_bellAnim = animations->animateSpring(
        m_bellFlash->opacity(), 1.0F, Style::spring(Tokens::springFade), [this](float v) { m_bellFlash->setOpacity(v); },
        [this, animations] {
          m_bellAnim = animations->animateSpring(
              1.0F, 0.0F, Style::spring(Tokens::springFadeOut), [this](float v) { m_bellFlash->setOpacity(v); },
              [this] {
                m_bellAnim = 0;
                m_bellFlash->setVisible(false);
              },
              this);
        },
        this);
  }

  void TerminalView::updateBlink(bool wanted) {
    const auto timeout = std::chrono::milliseconds(static_cast<int>(Tokens::componentTerminalCursorBlinkTimeoutMs));
    if (!wanted || std::chrono::steady_clock::now() - m_blinkSince >= timeout) {
      m_blinkTimer.stop();
      m_blink = wanted ? Blink::Expired : Blink::Steady;
      return;
    }
    if (m_blink == Blink::Shown || m_blink == Blink::Hidden) {
      return;
    }
    m_blink = Blink::Shown;
    m_blinkTimer.startRepeating(std::chrono::milliseconds(static_cast<int>(Tokens::motionCaretBlinkMs)), [this, timeout] {
      // A held frame (mode 2026) must not change; the refresh after the hold or the timeout restarts or ends it.
      if (m_session.renderHeld() || std::chrono::steady_clock::now() - m_blinkSince >= timeout) {
        m_blinkTimer.stop();
        m_blink = Blink::Steady;
        scheduleRedraw(Redraw::Dirty);
        return;
      }
      m_blink = m_blink == Blink::Shown ? Blink::Hidden : Blink::Shown;
      if (m_grid != nullptr) {
        m_grid->setCursor(m_blink == Blink::Hidden ? std::nullopt : m_cursor);
      }
      if (m_host.requestFrame) {
        m_host.requestFrame();
      }
    });
  }

  void TerminalView::restartBlink() {
    m_blinkSince = std::chrono::steady_clock::now();
    m_blinkTimer.stop();
    if (m_blink != Blink::Steady) {
      m_blink = Blink::Steady;
      scheduleRedraw(Redraw::Dirty);
    }
  }

  void TerminalView::updateFocus() {
    const bool focused = m_windowActive && m_areaFocused;
    if (focused == m_focused) {
      return;
    }
    m_focused = focused;
    if (!focused) {
      m_keysDown.clear();
    } else {
      restartBlink();
    }
    const bool report = m_session.withTerminal([](GhosttyTerminal t) {
      GhosttyTerminalModeConfig mode{.mode = GHOSTTY_MODE_FOCUS_EVENT, .value = false};
      return t != nullptr && ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_MODE, &mode) == GHOSTTY_SUCCESS && mode.value;
    });
    if (report) {
      std::uint8_t buf[8];
      std::size_t written = 0;
      if (ghostty_focus_encode(focused ? GHOSTTY_FOCUS_GAINED : GHOSTTY_FOCUS_LOST, buf, sizeof(buf), &written)
          == GHOSTTY_SUCCESS) {
        m_session.writeReport({buf, written});
      }
    }
    // Runs during scene teardown too: the grid may be gone, so the next frame redraws the cursor.
    scheduleRedraw(Redraw::Dirty);
  }

  namespace {
    // The host of a file:// URI when it is not this machine.
    std::optional<std::string> remoteHost(std::string_view uri) {
      if (!uri.starts_with("file://")) {
        return std::nullopt;
      }
      uri.remove_prefix(7);
      const std::string_view host = uri.substr(0, uri.find('/'));
      std::array<char, 256> own{};
      if (host.empty() || host == "localhost" || gethostname(own.data(), own.size() - 1) != 0) {
        return std::nullopt;
      }
      // fish reports the short name of a dotted hostname.
      const std::string_view self(own.data());
      if (host == self || host == self.substr(0, self.find('.'))) {
        return std::nullopt;
      }
      return std::string(host);
    }

    // A command line that opens a shell on another host or in a container, with the host or container it names.
    std::optional<Remote> opensRemoteShell(std::string_view command) {
      std::vector<std::string_view> words;
      for (const auto word : std::views::split(command, ' ')) {
        if (!word.empty()) {
          words.emplace_back(word.begin(), word.end());
        }
      }
      if (words.empty()) {
        return std::nullopt;
      }
      std::string_view tool = words[0];
      tool.remove_prefix(tool.rfind('/') == std::string_view::npos ? 0 : tool.rfind('/') + 1);
      // The first word after `from` that is no option; ssh options in `withArg` take the next word.
      const auto operand = [&](std::size_t from, std::string_view withArg) -> std::optional<std::string> {
        for (std::size_t i = from; i < words.size(); ++i) {
          if (!words[i].starts_with('-')) {
            const std::string_view target = words[i].substr(words[i].find('@') == std::string_view::npos ? 0 : words[i].find('@') + 1);
            return target.empty() ? std::nullopt : std::optional<std::string>(target);
          }
          if (words[i].size() == 2 && withArg.find(words[i][1]) != std::string_view::npos) {
            ++i;
          }
        }
        return std::nullopt;
      };
      if (tool == "ssh" || tool == "autossh" || tool == "mosh" || tool == "et") {
        return Remote{.kind = Remote::Kind::Ssh, .host = operand(1, "bBcDEeFIiJLlmOoPpQRSWw")};
      }
      // A container is named by -n/-c/--name/--container NAME, --name=NAME, or the first operand.
      const auto container = [&](std::size_t from) -> std::optional<std::string> {
        for (std::size_t i = from; i < words.size(); ++i) {
          const std::string_view w = words[i];
          if (w == "--") {
            break; // the command run inside
          }
          if ((w == "-n" || w == "-c" || w == "--name" || w == "--container") && i + 1 < words.size()) {
            return std::string(words[i + 1]);
          }
          if (w.starts_with("--name=") || w.starts_with("--container=")) {
            return std::string(w.substr(w.find('=') + 1));
          }
        }
        return operand(from, "cdnr");
      };
      if (tool == "distrobox-enter") {
        return Remote{.kind = Remote::Kind::Container, .host = container(1)};
      }
      const auto enter = std::ranges::find(words, std::string_view("enter"));
      if ((tool == "toolbox" || tool == "distrobox") && enter != words.end()) {
        return Remote{.kind = Remote::Kind::Container,
                      .host = container(static_cast<std::size_t>(enter - words.begin()) + 1)};
      }
      const auto has = [&](std::string_view w) { return std::ranges::contains(words, w); };
      if ((tool == "podman" || tool == "docker" || tool == "kubectl") && (has("exec") || has("run"))
          && (has("-it") || has("-ti"))) {
        return Remote{.kind = Remote::Kind::Container};
      }
      return std::nullopt;
    }
    // The schemes a link a program marked (OSC 8) may open.
    bool opens(std::string_view uri) {
      constexpr std::string_view kSchemes[] = {"http://", "https://", "mailto:", "file://"};
      return std::ranges::any_of(kSchemes, [&](std::string_view scheme) { return uri.starts_with(scheme); });
    }

    bool viewportRef(GhosttyTerminal t, int x, int row, GhosttyGridRef& ref) {
      const GhosttyPointCoordinate at{.x = static_cast<std::uint16_t>(x), .y = static_cast<std::uint32_t>(row)};
      return ghostty_terminal_grid_ref(t, {.tag = GHOSTTY_POINT_TAG_VIEWPORT, .value = {.coordinate = at}}, &ref)
             == GHOSTTY_SUCCESS;
    }

    // One codepoint per column of a viewport row, 0 for the spacer of a wide character.
    std::u32string rowText(GhosttyTerminal t, int row, int columns) {
      std::u32string text(static_cast<std::size_t>(columns), U' ');
      for (int x = 0; x < columns; ++x) {
        GhosttyGridRef ref{};
        GhosttyCell raw = 0;
        if (!viewportRef(t, x, row, ref) || ghostty_grid_ref_cell(&ref, &raw) != GHOSTTY_SUCCESS) {
          continue;
        }
        GhosttyCellWide wide = GHOSTTY_CELL_WIDE_NARROW;
        if (ghostty_cell_get(raw, GHOSTTY_CELL_DATA_WIDE, &wide) == GHOSTTY_SUCCESS
            && (wide == GHOSTTY_CELL_WIDE_SPACER_TAIL || wide == GHOSTTY_CELL_WIDE_SPACER_HEAD)) {
          text[static_cast<std::size_t>(x)] = 0;
          continue;
        }
        std::uint32_t codepoints[4];
        std::size_t count = 0;
        if (ghostty_grid_ref_graphemes(&ref, codepoints, 4, &count) == GHOSTTY_SUCCESS && count > 0) {
          text[static_cast<std::size_t>(x)] = codepoints[0];
        }
      }
      return text;
    }

    // The letter of a key press, 0 for any other key. On a layout without Latin letters it is the letter that a US
    // keyboard has there.
    char letterOf(const KeyboardEvent& event) {
      for (const std::uint32_t c : {event.unshifted, event.utf32}) {
        if (c < 0x80 && std::isalpha(static_cast<int>(c)) != 0) {
          return static_cast<char>(std::toupper(static_cast<int>(c)));
        }
      }
      static constexpr std::pair<std::uint32_t, char> kKeys[] = {
          {KEY_A, 'A'}, {KEY_B, 'B'}, {KEY_C, 'C'}, {KEY_D, 'D'}, {KEY_E, 'E'}, {KEY_F, 'F'}, {KEY_G, 'G'},
          {KEY_H, 'H'}, {KEY_I, 'I'}, {KEY_J, 'J'}, {KEY_K, 'K'}, {KEY_L, 'L'}, {KEY_M, 'M'}, {KEY_N, 'N'},
          {KEY_O, 'O'}, {KEY_P, 'P'}, {KEY_Q, 'Q'}, {KEY_R, 'R'}, {KEY_S, 'S'}, {KEY_T, 'T'}, {KEY_U, 'U'},
          {KEY_V, 'V'}, {KEY_W, 'W'}, {KEY_X, 'X'}, {KEY_Y, 'Y'}, {KEY_Z, 'Z'}};
      const auto it = std::ranges::find(kKeys, event.key, &std::pair<std::uint32_t, char>::first);
      return it != std::end(kKeys) ? it->second : '\0';
    }
  } // namespace

  std::string pathFromFileUri(std::string_view uri) {
    std::string_view rest = uri;
    if (rest.starts_with("file://")) {
      rest.remove_prefix(7);
      const auto slash = rest.find('/');
      // A remote shell's cwd is not a local path: no Files, no branch.
      if (remoteHost(uri) || slash == std::string_view::npos) {
        return {};
      }
      rest = rest.substr(slash);
    }
    std::string path;
    for (std::size_t i = 0; i < rest.size(); ++i) {
      if (rest[i] == '%' && i + 2 < rest.size() && std::isxdigit(static_cast<unsigned char>(rest[i + 1]))
          && std::isxdigit(static_cast<unsigned char>(rest[i + 2]))) {
        path += static_cast<char>(std::stoi(std::string(rest.substr(i + 1, 2)), nullptr, 16));
        i += 2;
      } else {
        path += rest[i];
      }
    }
    return path;
  }

  void TerminalView::noteCommandOutput() {
    auto* running = std::get_if<CommandRunning>(&m_command);
    if (running == nullptr) {
      return;
    }
    running->lastOutput = std::chrono::steady_clock::now();
    if (running->output == CommandOutput::Quiet) {
      running->output = CommandOutput::Active;
      if (m_host.commandOutput) {
        m_host.commandOutput(CommandOutput::Active);
      }
      syncContext();
    }
    if (!m_quietTimer.active()) {
      armQuiet(std::chrono::milliseconds(static_cast<int>(Tokens::componentTerminalCommandQuietMs)));
    }
  }

  // Output does not move the deadline; the timer re-arms for the rest when output came after it was set.
  void TerminalView::armQuiet(std::chrono::milliseconds delay) {
    m_quietTimer.start(delay, [this] {
      auto* running = std::get_if<CommandRunning>(&m_command);
      if (running == nullptr) {
        return;
      }
      const auto quiet = std::chrono::milliseconds(static_cast<int>(Tokens::componentTerminalCommandQuietMs));
      const auto since = std::chrono::steady_clock::now() - running->lastOutput;
      if (since < quiet) {
        armQuiet(std::chrono::ceil<std::chrono::milliseconds>(quiet - since));
        return;
      }
      running->output = CommandOutput::Quiet;
      if (m_host.commandOutput) {
        m_host.commandOutput(CommandOutput::Quiet);
      }
      syncContext();
    });
  }

  void TerminalView::onMark(const CommandMark& mark) {
    m_marksSeen = true;
    switch (mark.kind) {
    case CommandMark::Kind::OutputStart:
      // The last command sent no end mark (some shells drop it after Ctrl+C): it ends before the new one starts.
      if (std::holds_alternative<CommandRunning>(m_command) && m_host.commandEnded) {
        m_host.commandEnded(std::nullopt);
      }
      m_command = CommandRunning{
          .start = std::chrono::steady_clock::now(), .text = mark.command, .lastOutput = std::chrono::steady_clock::now()};
      if (m_host.commandStarted) {
        m_host.commandStarted(mark.command);
      }
      if (auto remote = opensRemoteShell(mark.command)) {
        setRemote(std::move(remote));
      }
      armQuiet(std::chrono::milliseconds(static_cast<int>(Tokens::componentTerminalCommandQuietMs)));
      break;
    case CommandMark::Kind::CommandEnd: {
      const auto* running = std::get_if<CommandRunning>(&m_command);
      const auto elapsed = running != nullptr ? std::chrono::steady_clock::now() - running->start
                                              : std::chrono::steady_clock::duration{};
      if (running != nullptr && m_settings.notifyLong && elapsed >= std::chrono::seconds(m_settings.notifySeconds)
          && (!m_focused || !m_settings.notifyUnfocusedOnly) && m_host.notify) {
        const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(elapsed).count();
        const std::string took =
            seconds >= 60 ? std::format("{} min {} s", seconds / 60, seconds % 60) : std::format("{} s", seconds);
        const bool failed = mark.exitCode.value_or(0) != 0;
        const std::string command = running->text.empty() ? i18n::tr("terminal.view.a-command") : running->text;
        std::string body = failed
            ? i18n::tr("terminal.view.command-failed-body", "command", command, "code", *mark.exitCode, "time", took)
            : i18n::tr("terminal.view.command-finished-body", "command", command, "time", took);
        notify(
            Notice{
                .title = i18n::tr(failed ? "terminal.view.command-failed" : "terminal.view.command-finished"),
                .body = std::move(body),
            },
            {}, {}
        );
      }
      if (running != nullptr && m_host.commandEnded) {
        m_host.commandEnded(mark.exitCode);
      }
      m_command = CommandIdle{};
      m_quietTimer.stop();
      break;
    }
    case CommandMark::Kind::PromptStart: updateCwd(); break;
    case CommandMark::Kind::InputStart: break;
    }
  }

  void TerminalView::updateCwd() {
    std::string uri = m_session.withTerminal([](GhosttyTerminal t) {
      GhosttyString pwd{};
      if (t == nullptr || ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_PWD, &pwd) != GHOSTTY_SUCCESS || pwd.len == 0) {
        return std::string{};
      }
      return std::string(reinterpret_cast<const char*>(pwd.ptr), pwd.len);
    });
    if (std::optional<std::string> host = remoteHost(uri)) {
      // A shell that a container command opened reports the container's own hostname.
      setRemote(Remote{.kind = m_remote ? m_remote->kind : Remote::Kind::Ssh, .host = std::move(host)});
    } else {
      setRemote(std::nullopt);
    }
    setCwd(pathFromFileUri(uri));
  }

  void TerminalView::setCwd(const std::string& path) {
    if (path.empty() || path == m_cwd) {
      return;
    }
    m_cwd = path;
    if (m_host.cwdChanged) {
      m_host.cwdChanged(m_cwd);
    }
  }

  // A known host that names the one a command (ssh) opened is the same place: no second move.
  void TerminalView::setRemote(std::optional<Remote> remote) {
    const bool same = (!m_remote && !remote)
        || (m_remote && remote && remote->host && (!m_remote->host || *m_remote->host == *remote->host));
    const bool learned = same && m_remote && remote && m_remote->host != remote->host;
    m_remote = std::move(remote);
    if ((!same || learned) && m_host.hostChanged) {
      m_host.hostChanged(m_remote, !same);
    }
  }

  // The image layers move with the grid origin: placements are in cells from the top-left viewport cell.
  void TerminalView::setGridOrigin(float x, float y) {
    m_grid->setGridOrigin(x, y);
    m_images->setOrigin(x, y);
    m_context->setOrigin(x, y);
    m_findLayer->setPosition(x, y);
  }

  TerminalView::ContextKey TerminalView::contextKey() {
    return m_session.withCommands([this](GhosttyTerminal t, const CommandIndex& index) {
      ContextKey key{.generation = index.generation(), .top = m_viewRow, .rows = viewRows()};
      if (t != nullptr) {
        ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_ACTIVE_SCREEN, &key.screen);
        ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_COLS, &key.cols);
      }
      return key;
    });
  }

  void TerminalView::syncContext() {
    if (m_grid == nullptr) {
      return; // a hidden view has no scene: the next build syncs it
    }
    using Caption = ContextItem::Caption;
    m_contextKey = contextKey();
    m_contextRows.clear();
    const auto now = std::chrono::steady_clock::now();
    const std::uint64_t top = m_viewRow;
    const std::uint64_t bottom = top + static_cast<std::uint64_t>(std::max(0, viewRows())) + 1;
    const char* homeEnv = std::getenv("HOME");
    const std::string home = homeEnv != nullptr ? homeEnv : "";
    const auto* command = std::get_if<CommandRunning>(&m_command);
    const bool printing = command != nullptr && command->output == CommandOutput::Active;
    auto placed = m_session.withCommands([&](GhosttyTerminal t, CommandIndex& index) {
      std::vector<ContextRow::Placed> out;
      GhosttyTerminalScreen screen = GHOSTTY_TERMINAL_SCREEN_PRIMARY;
      std::uint16_t cols = 0;
      // Prompt refs live on the primary screen; a full-screen program draws over it.
      if (t == nullptr || ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_ACTIVE_SCREEN, &screen) != GHOSTTY_SUCCESS
          || screen != GHOSTTY_TERMINAL_SCREEN_PRIMARY
          || ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_COLS, &cols) != GHOSTTY_SUCCESS) {
        return out;
      }
      const auto blank = [&](std::uint32_t row) {
        for (std::uint16_t x = 0; x < cols; ++x) {
          GhosttyPoint point{};
          point.tag = GHOSTTY_POINT_TAG_SCREEN;
          point.value.coordinate = {.x = x, .y = row};
          GhosttyGridRef ref{};
          GhosttyCell cell = 0;
          bool text = false;
          if (ghostty_terminal_grid_ref(t, point, &ref) == GHOSTTY_SUCCESS
              && ghostty_grid_ref_cell(&ref, &cell) == GHOSTTY_SUCCESS
              && ghostty_cell_get(cell, GHOSTTY_CELL_DATA_HAS_TEXT, &text) == GHOSTTY_SUCCESS && text) {
            return false;
          }
        }
        return true;
      };
      auto& entries = index.entries();
      for (auto it = entries.rbegin(); it != entries.rend(); ++it) {
        const auto row = CommandIndex::row(it->prompt.get(), GHOSTTY_POINT_TAG_SCREEN);
        if (!row || *row < top) {
          break;
        }
        if (*row < bottom) {
          m_contextRows.push_back(static_cast<std::uint16_t>(*row - top));
        }
        // A user prompt (starship, a styled PS1) keeps its own row: the pills go only in our blank row.
        if (*row >= bottom || !blank(*row)) {
          continue;
        }
        const std::string path = pathFromFileUri(it->cwdUri);
        ContextItem item;
        item.path = path;
        const bool inHome = !home.empty() && (path == home || path.starts_with(home + "/"));
        item.cwd = inHome ? "~" + path.substr(home.size()) : path;
        item.branch = it->branch;
        switch (it->phase) {
        case CommandEntry::Phase::Prompt: break;
        case CommandEntry::Phase::Running:
          item.caption = Caption::Running;
          // The elapsed time shows only while the program prints: a quiet one gets no 1 Hz frames.
          item.time = printing ? "running · " + formatClockTime(std::chrono::duration_cast<std::chrono::seconds>(now - it->started).count())
                               : "running";
          break;
        case CommandEntry::Phase::Done:
          item.caption = it->exitCode.value_or(0) == 0 ? Caption::Done : Caption::Failed;
          item.exit = std::format("exit {}", it->exitCode.value_or(0));
          item.time = formatTook(it->duration);
          break;
        }
        out.push_back({.row = static_cast<std::uint32_t>(*row - top), .item = std::move(item)});
      }
      return out;
    });
    const bool running = std::ranges::any_of(placed, [](const ContextRow::Placed& p) {
      return p.item.caption == Caption::Running;
    });
    const float inset = (kInset + padding()) * m_uiScale;
    // The band reaches one space step past the grid on both sides.
    m_context->sync(std::move(placed), m_grid->cellHeight(), m_width - 2.0F * inset + 2.0F * Tokens::spaceP8 * m_uiScale,
                    m_uiScale, {.family = gridFont(m_settings, m_theme), .size = static_cast<float>(m_settings.fontSize) * m_uiScale},
                    m_bandInks);
    if (m_host.requestFrame) {
      m_host.requestFrame(); // frame() applies the rows
    }
    if (running && printing && !m_contextTick.active()) {
      m_contextTick.startRepeating(*m_host.shownTimers, std::chrono::seconds(1), [this] { syncContext(); });
    } else if (!running || !printing) {
      m_contextTick.stop();
    }
  }

  void TerminalView::scheduleRedraw(Redraw redraw) {
    m_redraw = std::max(m_redraw, redraw);
    if (m_host.requestFrame) {
      m_host.requestFrame();
    }
  }

  GhosttyPointCoordinate TerminalView::cellAt(float localX, float localY) const {
    const float col = std::floor((localX - (kInset + padding()) * m_uiScale) / m_grid->cellWidth());
    const float cellH = m_grid->cellHeight();
    const float fraction = m_scrollPx - static_cast<float>(m_viewRow) * cellH;
    const float row = std::floor((localY - (kTopInset + padding()) * m_uiScale + fraction) / cellH);
    const auto y = static_cast<int>(std::clamp(row, 0.0F, static_cast<float>(viewRows() - 1)));
    const auto x = m_grid->logicalColumn(y, static_cast<int>(std::clamp(col, 0.0F, static_cast<float>(m_grid->columns() - 1))));
    return {.x = static_cast<std::uint16_t>(x), .y = static_cast<std::uint32_t>(y)};
  }

  int TerminalView::overlayPreedit(int x, std::uint32_t fg, std::uint32_t bg) {
    int col = x;
    for (const char32_t cp : decodeUtf8(m_preedit)) {
      const int width = std::max<int>(1, ghostty_unicode_codepoint_width(cp));
      if (col + width > static_cast<int>(m_rowBuffer.size())) {
        break;
      }
      m_rowBuffer[static_cast<std::size_t>(col)] = TerminalCell{
          .codepoint = cp,
          .fg = fg,
          .bg = bg,
          .flags = static_cast<std::uint16_t>(TerminalCell::Background | TerminalCell::Underline
                                              | (width == 2 ? TerminalCell::Wide : 0)),
      };
      if (width == 2) {
        m_rowBuffer[static_cast<std::size_t>(col) + 1] =
            TerminalCell{.codepoint = 0, .fg = fg, .bg = bg, .flags = TerminalCell::Background};
      }
      col += width;
    }
    return col - x;
  }

  TextInputState TerminalView::textInputState() const {
    float sceneX = 0.0F;
    float sceneY = 0.0F;
    if (m_area != nullptr) {
      Node::absolutePosition(m_area, sceneX, sceneY);
    }
    const float cellW = m_grid != nullptr ? m_grid->cellWidth() : 1.0F;
    const float cellH = m_grid != nullptr ? m_grid->cellHeight() : 1.0F;
    return TextInputState{
        .cursorRectX = static_cast<std::int32_t>(std::lround(sceneX + (kInset + padding()) * m_uiScale + static_cast<float>(m_grid->visualColumn(static_cast<int>(m_cursorCell.y), m_cursorCell.x)) * cellW)),
        .cursorRectY = static_cast<std::int32_t>(
            std::lround(sceneY + (kTopInset + padding()) * m_uiScale + static_cast<float>(m_cursorCell.y) * cellH)),
        .cursorRectWidth = static_cast<std::int32_t>(std::max(1L, std::lround(cellW))),
        .cursorRectHeight = static_cast<std::int32_t>(std::max(1L, std::lround(cellH))),
        .sendSurroundingText = false,
    };
  }

  void TerminalView::textInputApplyEdit(const TextInputEdit& edit) {
    if (edit.hasPreedit && edit.preeditText != m_preedit) {
      m_preedit = edit.preeditText;
      scheduleRedraw(Redraw::All);
    }
    if (m_linkLetters && edit.hasCommitText && edit.commitText.size() == 1
        && std::isalpha(static_cast<unsigned char>(edit.commitText.front())) != 0) {
      const auto letter = static_cast<unsigned char>(edit.commitText.front());
      typeLinkLetter(static_cast<char>(std::toupper(letter)), std::isupper(letter) != 0);
      return;
    }
    if (edit.hasCommitText && !edit.commitText.empty()) {
      scrollToBottom();
      m_session.write({reinterpret_cast<const std::uint8_t*>(edit.commitText.data()), edit.commitText.size()});
    }
  }

  void TerminalView::setSecureInput(bool secure, InputDispatcher& input) {
    m_secureInput = secure;
    if (secure) {
      textInputResetPreedit();
    }
    if (m_area != nullptr) {
      input.setTextInputClient(*m_area, secure ? nullptr : this);
    }
  }

  void TerminalView::textInputResetPreedit() {
    if (!m_preedit.empty()) {
      m_preedit.clear();
      scheduleRedraw(Redraw::All);
    }
  }

  void TerminalView::textInputActivated(TextInputService& service) { m_textInput = &service; }

  void TerminalView::textInputDeactivated(TextInputService& service) {
    if (m_textInput == &service) {
      m_textInput = nullptr;
    }
  }

  std::uint32_t TerminalView::modifiers() const {
    return m_host.modifiers ? m_host.modifiers() : 0;
  }

  void TerminalView::markSizedRuns(std::uint16_t y) {
    // The render state has no link URIs; the terminal may be ahead of it, but then the row is dirty and fills again.
    m_session.withTerminal([&](GhosttyTerminal t) {
      std::string previous;
      for (int x = 0; x < static_cast<int>(m_rowBuffer.size()); ++x) {
        TerminalCell& cell = m_rowBuffer[static_cast<std::size_t>(x)];
        if ((cell.flags & TerminalCell::Sized) == 0) {
          previous.clear();
          continue;
        }
        std::string uri = t != nullptr ? hyperlinkUri(t, x, y) : std::string();
        const std::optional<TextSize> size = textSizeOfUri(uri);
        if (!size) {
          cell.flags &= static_cast<std::uint16_t>(~TerminalCell::Sized);
          previous.clear();
          continue;
        }
        if (uri != previous) {
          cell.flags |= TerminalCell::SizedStart; // the run number in the URI tells adjacent runs apart
        }
        cell.textScale = static_cast<std::uint8_t>(size->s);
        cell.textFraction = static_cast<std::uint8_t>(size->n << 4 | size->d);
        cell.textAlign = static_cast<std::uint8_t>(size->v << 2 | size->h);
        previous = std::move(uri);
      }
    });
  }

  std::optional<TerminalView::HoverLink> TerminalView::linkAt(GhosttyPointCoordinate cell) {
    // Lines a program may have broken one path over, read around the pointer's line (findLink joins up to 4 words).
    constexpr int kProgramLines = 3;
    const int columns = m_grid->columns();
    const int viewportRows = m_grid->rows();
    const int y = static_cast<int>(cell.y);
    std::vector<std::u32string> texts;
    std::vector<bool> wrapped;
    int top = y;
    std::string osc8;
    std::vector<RowSpan> osc8Spans;
    m_session.withTerminal([&](GhosttyTerminal t) {
      if (t == nullptr) {
        return;
      }
      std::vector<std::int8_t> wrapOf(static_cast<std::size_t>(std::max(viewportRows, 0)), -1);
      const auto wraps = [&](int row) {
        if (row < 0 || row >= viewportRows) {
          return false;
        }
        std::int8_t& known = wrapOf[static_cast<std::size_t>(row)];
        if (known < 0) {
          GhosttyGridRef ref{};
          GhosttyRow raw{};
          bool wrap = false;
          known = viewportRef(t, 0, row, ref) && ghostty_grid_ref_row(&ref, &raw) == GHOSTTY_SUCCESS
                          && ghostty_row_get(raw, GHOSTTY_ROW_DATA_WRAP, &wrap) == GHOSTTY_SUCCESS && wrap
                      ? 1
                      : 0;
        }
        return known == 1;
      };
      const auto uriAt = [&](int x, int row) { return hyperlinkUri(t, x, static_cast<std::uint32_t>(row)); };
      osc8 = uriAt(cell.x, y);
      if (textSizeOfUri(osc8)) {
        osc8.clear(); // a sized text run (OSC 66), not a link
      }
      if (!osc8.empty()) {
        // The run of cells with this link, continuing across rows the terminal wrapped.
        int startRow = y;
        int start = cell.x;
        while (true) {
          if (start > 0 && uriAt(start - 1, startRow) == osc8) {
            --start;
          } else if (start == 0 && wraps(startRow - 1) && uriAt(columns - 1, startRow - 1) == osc8) {
            --startRow;
            start = columns - 1;
          } else {
            break;
          }
        }
        int endRow = y;
        int end = cell.x + 1;
        while (true) {
          if (end < columns && uriAt(end, endRow) == osc8) {
            ++end;
          } else if (end == columns && wraps(endRow) && endRow + 1 < viewportRows && uriAt(0, endRow + 1) == osc8) {
            ++endRow;
            end = 1;
          } else {
            break;
          }
        }
        for (int row = startRow; row <= endRow; ++row) {
          osc8Spans.push_back({.row = row, .start = row == startRow ? start : 0, .end = row == endRow ? end : columns});
        }
        return;
      }
      // The pointer's wrapped line and kProgramLines lines on each side.
      const auto lineStart = [&](int row) {
        while (wraps(row - 1)) {
          --row;
        }
        return row;
      };
      const auto lineEnd = [&](int row) {
        while (row + 1 < viewportRows && wraps(row)) {
          ++row;
        }
        return row;
      };
      top = lineStart(y);
      int bottom = lineEnd(y);
      for (int i = 0; i < kProgramLines && top > 0; ++i) {
        top = lineStart(top - 1);
      }
      for (int i = 0; i < kProgramLines && bottom + 1 < viewportRows; ++i) {
        bottom = lineEnd(bottom + 1);
      }
      for (int row = top; row <= bottom; ++row) {
        texts.push_back(rowText(t, row, columns));
        wrapped.push_back(wraps(row));
      }
    });
    if (!osc8.empty()) {
      if (!opens(osc8)) {
        return std::nullopt;
      }
      return HoverLink{.spans = std::move(osc8Spans), .uri = std::move(osc8)};
    }
    std::string cwd = programCwd();
    // A redraw rescans a shown link; unchanged text keeps its answer without checking paths on disk again.
    if (!m_linkScan || m_linkScan->texts != texts || m_linkScan->wrapped != wrapped || m_linkScan->top != top
        || m_linkScan->y != y || m_linkScan->x != cell.x || m_linkScan->cwd != cwd) {
      std::vector<LinkRow> rows;
      for (std::size_t i = 0; i < texts.size(); ++i) {
        rows.push_back({.cells = texts[i], .wraps = wrapped[i]});
      }
      std::optional<RowLink> found = findLink(rows, y - top, cell.x, cwd);
      m_linkScan = LinkScan{.texts = std::move(texts), .wrapped = std::move(wrapped), .top = top, .y = y, .x = cell.x,
                            .cwd = std::move(cwd), .found = std::move(found)};
    }
    if (!m_linkScan->found) {
      return std::nullopt;
    }
    HoverLink link{.spans = m_linkScan->found->spans, .uri = m_linkScan->found->uri};
    for (RowSpan& span : link.spans) {
      span.row += top;
    }
    return link;
  }

  // Relative paths resolve where the program that printed them runs: a foreground job's directory (an agent's project),
  // else the directory the shell reported, else the shell's own.
  std::string TerminalView::programCwd() {
    if (!m_remote && (m_cwd.empty() || m_session.foregroundJob())) {
      if (std::string job = m_session.foregroundCwd(); !job.empty()) {
        return job;
      }
    }
    return m_cwd;
  }

  std::vector<TerminalView::HoverLink> TerminalView::linksOnScreen() {
    const int columns = m_grid->columns();
    const int rows = viewRows();
    std::vector<std::u32string> texts;
    std::vector<bool> wrapped;
    std::vector<HoverLink> links;
    std::vector<std::u32string> marked; // the text of each marked link
    m_session.withTerminal([&](GhosttyTerminal t) {
      if (t == nullptr) {
        return;
      }
      std::string previous; // the link of the cell before, across rows the terminal wrapped
      for (int row = 0; row < rows; ++row) {
        GhosttyGridRef ref{};
        GhosttyRow raw{};
        bool wrap = false;
        wrapped.push_back(viewportRef(t, 0, row, ref) && ghostty_grid_ref_row(&ref, &raw) == GHOSTTY_SUCCESS
                          && ghostty_row_get(raw, GHOSTTY_ROW_DATA_WRAP, &wrap) == GHOSTTY_SUCCESS && wrap);
        std::u32string& text = texts.emplace_back(rowText(t, row, columns));
        if (row > 0 && !wrapped[static_cast<std::size_t>(row - 1)]) {
          previous.clear();
        }
        for (int x = 0; x < columns; ++x) {
          std::string uri = hyperlinkUri(t, x, static_cast<std::uint32_t>(row));
          if (!uri.empty() && !textSizeOfUri(uri)) {
            // The text of a marked link is no second link.
            const char32_t cell = std::exchange(text[static_cast<std::size_t>(x)], U' ');
            if (!opens(uri)) {
              uri.clear();
            } else if (uri != previous) {
              links.push_back({.spans = {{.row = row, .start = x, .end = x + 1}}, .uri = uri});
              marked.emplace_back();
            } else if (RowSpan& last = links.back().spans.back(); last.row == row) {
              last.end = x + 1;
            } else {
              links.back().spans.push_back({.row = row, .start = x, .end = x + 1});
            }
            if (!uri.empty()) {
              marked.back() += cell;
            }
          } else {
            uri.clear();
          }
          previous = std::move(uri);
        }
      }
    });
    for (std::size_t i = 0; i < links.size(); ++i) {
      const std::string& uri = links[i].uri;
      links[i].hint = linkHint(uri, uri.starts_with("file://") ? pathFromFileUri(uri) : std::string(), marked[i]);
    }
    std::vector<LinkRow> read;
    for (std::size_t i = 0; i < texts.size(); ++i) {
      read.push_back({.cells = texts[i], .wraps = wrapped[i]});
    }
    for (RowLink& link : findLinks(read, programCwd())) {
      links.push_back({.spans = std::move(link.spans), .uri = std::move(link.uri)});
    }
    std::ranges::stable_sort(links, {}, [](const HoverLink& link) {
      return std::pair(link.spans.front().row, link.spans.front().start);
    });
    return links;
  }

  void TerminalView::toggleLinkLetters() {
    if (m_linkLetters) {
      closeLinkLetters();
      return;
    }
    if (m_grid == nullptr || m_renderer == nullptr || m_grid->columns() <= 0) {
      return;
    }
    clearLink();
    LinkLetters open;
    std::vector<HoverLink> links = linksOnScreen();
    const std::vector<std::string> letters = linkLetters(links.size());
    links.resize(letters.size());
    const float s = m_uiScale;
    const float cw = m_grid->cellWidth();
    const float ch = m_grid->cellHeight();
    auto layer = std::make_unique<Node>();
    layer->setZIndex(0); // above the text
    const float pad = Tokens::spaceP4 * s;
    for (std::size_t i = 0; i < links.size(); ++i) {
      const RowSpan& first = links[i].spans.front();
      auto chip = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center, .paddingV = 0.0F, .paddingH = pad,
                           .fill = colorSpecFromRole(ColorRole::Accent), .radius = Style::scaledRadius(Tokens::radiusR4, s),
                           .minWidth = ch, .height = ch});
      chip->addChild(ui::label({.text = letters[i], .fontSize = Tokens::typeFootnote.size * s, .fontWeight = FontWeight::Bold,
                                .color = colorSpecFromRole(ColorRole::OnAccent), .maxLines = 1}));
      if (!links[i].hint.empty()) {
        // The end of a host says whose it is: a long one loses its start.
        chip->setGap(Tokens::spaceP8 * s);
        chip->addChild(ui::label({.text = links[i].hint, .fontSize = Tokens::typeFootnote.size * s,
                                  .color = colorSpecFromRole(ColorRole::OnAccent), .maxWidth = 240.0F * s, .maxLines = 1,
                                  .ellipsize = TextEllipsize::Start}));
      }
      chip->layout(*m_renderer);
      const float x = static_cast<float>(m_grid->visualColumn(first.row, first.start)) * cw;
      // A link further right on the same row keeps its letter clear of the edge.
      const float right = static_cast<float>(m_grid->columns()) * cw - chip->width();
      chip->setPosition(std::round(std::max(-pad, std::min(x - pad, right))),
                        std::round(static_cast<float>(first.row) * ch));
      open.links.push_back({.link = std::move(links[i]), .letters = letters[i], .chip = layer->addChild(std::move(chip))});
    }
    const float h = Tokens::sizeControlM * s;
    auto legend = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP16 * s, .paddingH = Tokens::spaceP16 * s,
                           .fill = colorSpecFromRole(ColorRole::SolidRegular), .radius = h / 2.0F,
                           .border = colorSpecFromRole(ColorRole::Stroke), .borderWidth = 0.5F * s, .height = h});
    const auto say = [&](const char* key, ColorRole color) {
      legend->addChild(ui::label({.text = i18n::tr(key), .fontSize = Tokens::typeFootnote.size * s,
                                  .color = colorSpecFromRole(color), .maxLines = 1}));
    };
    if (open.links.empty()) {
      say("terminal.view.links-none", ColorRole::Label1);
    } else {
      say("terminal.view.links-open", ColorRole::Label1);
      say("terminal.view.links-copy", ColorRole::Label2);
    }
    legend->layout(*m_renderer);
    const float inset = Tokens::spaceP16 * s;
    legend->setPosition(std::round((m_width - legend->width()) / 2.0F - m_grid->x()),
                        std::round(m_height - legend->height() - inset - m_grid->y()));
    layer->addChild(std::move(legend));
    open.layer = m_grid->addChild(std::move(layer));
    kLog.debug("link letters on {} links, {} with their address", open.links.size(),
               std::ranges::count_if(open.links, [](const LinkLetter& link) { return !link.link.hint.empty(); }));
    if (open.links.empty()) {
      m_linkLettersTimer.start(std::chrono::milliseconds(1600), [this] { closeLinkLetters(); });
    }
    m_linkLetters = std::move(open);
    scheduleRedraw(Redraw::All);
  }

  void TerminalView::closeLinkLetters() {
    if (!m_linkLetters) {
      return;
    }
    m_linkLettersTimer.stop();
    if (m_grid != nullptr) {
      m_grid->removeChild(m_linkLetters->layer);
    }
    m_linkLetters.reset();
    scheduleRedraw(Redraw::All);
  }

  void TerminalView::typeLinkLetter(char letter, bool copy) {
    const std::string typed = m_linkLetters->typed + letter;
    bool any = false;
    for (const LinkLetter& link : m_linkLetters->links) {
      if (link.letters == typed) {
        const std::string uri = link.link.uri;
        closeLinkLetters();
        if (copy) {
          const std::string path = uri.starts_with("file://") ? pathFromFileUri(uri) : std::string();
          if (TextClipboard* clipboard = Input::textClipboard(); clipboard != nullptr) {
            clipboard->setClipboardText(path.empty() ? uri : path);
          }
        } else if (m_host.openUri) {
          m_host.openUri(uri);
        }
        return;
      }
      any = any || link.letters.starts_with(typed);
    }
    if (!any) {
      closeLinkLetters();
      return;
    }
    m_linkLetters->typed = typed;
    for (const LinkLetter& link : m_linkLetters->links) {
      link.chip->setVisible(link.letters.starts_with(typed));
    }
    scheduleRedraw(Redraw::All);
  }

  bool TerminalView::linkLetterKey(const KeyboardEvent& event) {
    switch (event.key) {
      case KEY_LEFTSHIFT:
      case KEY_RIGHTSHIFT:
      case KEY_LEFTCTRL:
      case KEY_RIGHTCTRL:
      case KEY_LEFTALT:
      case KEY_RIGHTALT:
      case KEY_CAPSLOCK: return true;
      default: break;
    }
    if (m_linkLetters->links.empty()) {
      closeLinkLetters();
      return false; // there is nothing to pick: the key is for the program
    }
    if (m_settings.keys.match(event.sym, event.unshifted, event.modifiers) == Action::OpenLinks) {
      closeLinkLetters();
      return true;
    }
    if ((event.modifiers & (KeyMod::Ctrl | KeyMod::Alt | KeyMod::Super)) != 0) {
      closeLinkLetters();
      return false;
    }
    if (const char letter = letterOf(event); letter != '\0') {
      typeLinkLetter(letter, (event.modifiers & KeyMod::Shift) != 0);
    } else {
      closeLinkLetters();
    }
    return true;
  }

  void TerminalView::setFindQuery(const std::string& query, FindOptions options) {
    if (!std::holds_alternative<TerminalFind>(m_find)) {
      m_find.emplace<TerminalFind>();
    }
    m_session.withTerminal([&](GhosttyTerminal t) { std::get<TerminalFind>(m_find).setQuery(t, query, options); });
    m_marksDirty = true;
    scheduleRedraw(Redraw::All);
  }

  void TerminalView::findStep(bool older) {
    auto* find = std::get_if<TerminalFind>(&m_find);
    if (find == nullptr) {
      return;
    }
    m_session.withTerminal([&](GhosttyTerminal) { find->step(older); });
    scheduleRedraw(Redraw::All);
  }

  TerminalView::FindStatus TerminalView::findStatus() {
    FindStatus status;
    if (const auto* find = std::get_if<TerminalFind>(&m_find); find != nullptr) {
      m_session.withTerminal([&](GhosttyTerminal) {
        status = {.total = find->total(),
                  .current = find->index() ? std::optional<std::size_t>(*find->index() + 1) : std::nullopt,
                  .error = find->error()};
      });
    }
    return status;
  }

  void TerminalView::closeFind() {
    if (!std::holds_alternative<TerminalFind>(m_find)) {
      return;
    }
    m_session.withTerminal([&](GhosttyTerminal) { m_find = FindClosed{}; });
    m_session.historyRead();
    m_marksDirty = true;
    if (m_findRing != nullptr) {
      m_findRing->setVisible(false);
    }
    scheduleRedraw(Redraw::All);
  }

  void TerminalView::updateMarks() {
    if (m_scrollbar == nullptr) {
      return;
    }
    if (const auto* find = std::get_if<TerminalFind>(&m_find)) {
      m_scrollbar->setMarks(find->marks());
      m_scrollbar->setCurrentMark(find->currentMark(), colorSpecFromRole(ColorRole::TermFindRing));
      return;
    }
    const std::uint64_t total = m_scrollState.total;
    m_scrollbar->setMarks(m_session.withCommands([&](GhosttyTerminal, const CommandIndex& index) {
      std::vector<float> marks;
      for (const auto& entry : index.entries()) {
        if (const auto row = CommandIndex::row(entry.prompt.get(), GHOSTTY_POINT_TAG_SCREEN); row && total > 0) {
          marks.push_back(static_cast<float>(*row) / static_cast<float>(total));
        }
      }
      return marks;
    }));
    m_scrollbar->setCurrentMark(std::nullopt, {});
  }

  void TerminalView::updateLink(bool ctrl, bool rescan) {
    if (m_grid == nullptr || m_grid->columns() <= 0 || m_grid->rows() <= 0) {
      return;
    }
    const GhosttyPointCoordinate cell = cellAt(m_pointerX, m_pointerY);
    std::optional<HoverLink> next = m_link;
    // linkAt scans the row and stats paths: only when the cell, Ctrl or the text changed.
    if (rescan || !m_linkProbe || m_linkProbe->ctrl != ctrl || m_linkProbe->cell.x != cell.x
        || m_linkProbe->cell.y != cell.y) {
      // A program that tracks the mouse owns plain clicks; Ctrl still reaches links.
      next = ctrl || !mouseTracking() ? linkAt(cell) : std::nullopt;
      m_linkProbe = LinkProbe{.cell = cell, .ctrl = ctrl};
    }
    applyLink(std::move(next));
  }

  void TerminalView::clearLink() {
    m_linkProbe.reset();
    applyLink(std::nullopt);
  }

  void TerminalView::updatePointerShape() {
    // libghostty's shapes are the W3C names in their own order; cursor-shape-v1 numbers them differently.
    static constexpr ::CursorShape kShapes[] = {
        ::CursorShape::Default,     ::CursorShape::ContextMenu,
        ::CursorShape::Help,        ::CursorShape::Pointer,
        ::CursorShape::Progress,    ::CursorShape::Wait,
        ::CursorShape::Cell,        ::CursorShape::Crosshair,
        ::CursorShape::Text,        ::CursorShape::VerticalText,
        ::CursorShape::Alias,       ::CursorShape::Copy,
        ::CursorShape::Move,        ::CursorShape::NoDrop,
        ::CursorShape::NotAllowed, ::CursorShape::Grab,
        ::CursorShape::Grabbing,    ::CursorShape::AllScroll,
        ::CursorShape::ColResize,  ::CursorShape::RowResize,
        ::CursorShape::NResize,    ::CursorShape::EResize,
        ::CursorShape::SResize,    ::CursorShape::WResize,
        ::CursorShape::NeResize,   ::CursorShape::NwResize,
        ::CursorShape::SeResize,   ::CursorShape::SwResize,
        ::CursorShape::EwResize,   ::CursorShape::NsResize,
        ::CursorShape::NeswResize, ::CursorShape::NwseResize,
        ::CursorShape::ZoomIn,     ::CursorShape::ZoomOut,
    };
    if (m_area == nullptr) {
      return;
    }
    const auto index = static_cast<std::size_t>(m_programShape);
    // nullopt: the grid's own shape.
    const std::optional<::CursorShape> program =
        m_programShape != GHOSTTY_MOUSE_SHAPE_TEXT && index < std::size(kShapes) ? std::optional(kShapes[index]) : std::nullopt;
    m_area->setCursorShape(m_link || m_overPill ? ::CursorShape::Pointer : program);
  }

  void TerminalView::applyLink(std::optional<HoverLink> next) {
    const bool overPill = m_context != nullptr && m_context->hitTest(m_pointerX, m_pointerY).has_value();
    if (next == m_link && overPill == m_overPill) {
      return;
    }
    const bool linkChanged = next != m_link;
    m_link = std::move(next);
    m_overPill = overPill;
    updatePointerShape();
    if (linkChanged) {
      if (m_link && m_linkAnchor != nullptr && m_grid != nullptr) {
        const float cw = m_grid->cellWidth();
        const float ch = m_grid->cellHeight();
        const RowSpan& first = m_link->spans.front();
        m_linkAnchor->setPosition(static_cast<float>(first.start) * cw, static_cast<float>(first.row) * ch);
        m_linkAnchor->setSize(static_cast<float>(first.end - first.start) * cw, ch);
      }
      setPreview(m_link ? Preview{PreviewArmed{}} : Preview{PreviewOff{}});
    }
    scheduleRedraw(Redraw::All);
  }

  int TerminalView::previewPx() const {
    return static_cast<int>(std::lround(Tokens::componentTooltipPreview * m_uiScale * m_deviceScale));
  }

  void TerminalView::setPreview(Preview next) {
    if (const auto* shown = std::get_if<PreviewShown>(&m_preview); shown != nullptr && !shown->thumbPath.empty()) {
      m_host.thumbnails->release(shown->thumbPath, shown->thumbPx);
    }
    m_preview = std::move(next);
    m_previewTimer.stop();
    if (std::holds_alternative<PreviewArmed>(m_preview)) {
      m_previewTimer.start(std::chrono::milliseconds(Tokens::componentTooltipDelayMs), [this] { showPreview(); });
    }
    if (m_area != nullptr) {
      m_area->requestTooltipRefresh();
    }
  }

  // Armed implies m_link: a link change re-arms or turns the preview off.
  void TerminalView::showPreview() {
    PreviewShown shown;
    shown.content.title = m_link->uri;
    if (m_link->uri.starts_with("file://")) {
      if (const std::filesystem::path path = pathFromFileUri(m_link->uri); !path.empty()) {
        shown.content.title = path.has_filename() ? path.filename().string() : path.string();
        if (const auto info = statFile(path)) {
          shown.content.detail = info->isDir ? fileKindLabel(*info)
                                             : fileKindLabel(*info) + " · " + formatFileSize(info->size);
          if (m_host.thumbnails != nullptr && info->contentType.starts_with("image/")) {
            shown.thumbPath = path.string();
            shown.thumbPx = previewPx();
            shown.content.image =
                m_host.thumbnails->acquire(shown.thumbPath, shown.thumbPx, ThumbnailService::Priority::Now);
          }
        }
      }
    }
    setPreview(std::move(shown));
  }

  void TerminalView::pointerButton(std::uint32_t button, float localX, float localY, bool pressed,
                                   std::uint32_t time) {
    if (m_grid == nullptr || m_grid->columns() <= 0 || m_grid->rows() <= 0) {
      return;
    }
    if (pressed) m_session.reclaimSize();
    if (pressed) closeLinkLetters();
    const GhosttyMouseButton mouse = button == BTN_LEFT     ? GHOSTTY_MOUSE_BUTTON_LEFT
                                     : button == BTN_MIDDLE ? GHOSTTY_MOUSE_BUTTON_MIDDLE
                                                            : GHOSTTY_MOUSE_BUTTON_RIGHT;
    if (pressed && button != BTN_LEFT) {
      flushWordCopy();
      m_clicks.reset();
    }
    if (button == BTN_LEFT && pressed && m_link && (modifiers() & KeyMod::Ctrl) != 0) {
      flushWordCopy();
      m_clicks.reset();
      if (m_host.openUri) {
        m_host.openUri(m_link->uri);
      }
      return;
    }
    if (button == BTN_LEFT && pressed) {
      if (const auto pill = m_context->hitTest(localX, localY)) {
        flushWordCopy();
        m_clicks.reset();
        if (pill->pill == ContextRow::Hit::Pill::Branch) {
          if (TextClipboard* clipboard = Input::textClipboard(); clipboard != nullptr) {
            clipboard->setClipboardText(pill->value);
          }
        } else if (m_host.openUri) {
          m_host.openUri(fileUri(pill->value));
        }
        return;
      }
    }
    const std::uint32_t bit = 1U << mouse;
    const std::uint32_t mods = modifiers();
    // Shift bypasses mouse reporting so the user can still select; a reported press always gets its release.
    const bool reported = (m_buttonsReported & bit) != 0;
    if ((pressed && (mods & KeyMod::Shift) == 0) || (!pressed && reported)) {
      if (pressed) {
        m_buttonsReported |= bit;
      } else {
        m_buttonsReported &= ~bit;
      }
      if (reportMouse(pressed ? GHOSTTY_MOUSE_ACTION_PRESS : GHOSTTY_MOUSE_ACTION_RELEASE, mouse, localX, localY,
                      mods)) {
        if (pressed && button == BTN_LEFT) {
          flushWordCopy();
          m_clicks.reset();
        }
        return;
      }
      m_buttonsReported &= ~bit;
    }
    if (button == BTN_MIDDLE && pressed) {
      if (TextClipboard* clipboard = Input::textClipboard(); clipboard != nullptr) {
        clipboard->requestPrimaryText([this, alive = std::weak_ptr<bool>(m_alive)](std::optional<std::string> text) {
          if (!alive.expired() && text) {
            pasteText(*text);
          }
        });
      }
      return;
    }
    if (button == BTN_RIGHT && pressed) {
      if (m_host.contextMenu) {
        float sceneX = 0.0F;
        float sceneY = 0.0F;
        Node::absolutePosition(m_area, sceneX, sceneY);
        m_host.contextMenu(sceneX + localX, sceneY + localY);
      }
      return;
    }
    if (button != BTN_LEFT) {
      return;
    }
    if (pressed) {
      const GhosttyPointCoordinate cell = cellAt(localX, localY);
      const int count = m_clicks.press(time, localX, localY);
      if (count == 1) {
        flushWordCopy();
        // Looked up here, not from hover: a tap has no motion before its press.
        auto link = mouseTracking() ? std::nullopt : linkAt(cell);
        m_session.withTerminal([&](GhosttyTerminal t) {
          GhosttyTrackedGridRef ref = nullptr;
          if (t != nullptr) {
            (void)ghostty_terminal_grid_ref_track(t, {.tag = GHOSTTY_POINT_TAG_VIEWPORT, .value = {.coordinate = cell}},
                                                  &ref);
          }
          m_drag = DragSelecting{.anchor = cell,
                                 .anchorRef = TrackedRef(ref),
                                 .startX = localX,
                                 .startY = localY,
                                 .link = link ? std::optional(std::move(link->uri)) : std::nullopt};
        });
      } else {
        endDrag();
        if (!selectAround(cell, count)) {
          flushWordCopy();
        } else if (count == 2) {
          publishWord();
        } else {
          publishSelection();
        }
      }
      return;
    }
    if (!m_wordCopy.empty()) {
      m_wordCopyTimer.start(std::chrono::milliseconds(MultiClick::kIntervalMs), [this] { flushWordCopy(); });
    }
    const auto* drag = std::get_if<DragSelecting>(&m_drag);
    // A click without a drag clears the selection and opens the link it hit.
    if (drag != nullptr && !drag->moved) {
      clearSelection();
      if (drag->link && m_host.openUri) {
        m_host.openUri(*drag->link);
      }
    } else if (drag != nullptr) {
      publishSelection();
    }
    endDrag();
  }

  void TerminalView::endDrag() {
    m_dragScroll.stop();
    m_dragScrollRows = 0.0F;
    if (std::holds_alternative<DragSelecting>(m_drag)) {
      m_session.withTerminal([&](GhosttyTerminal) { m_drag = DragIdle{}; });
    }
  }

  void TerminalView::releaseReportedButtons() {
    for (const GhosttyMouseButton b :
         {GHOSTTY_MOUSE_BUTTON_LEFT, GHOSTTY_MOUSE_BUTTON_MIDDLE, GHOSTTY_MOUSE_BUTTON_RIGHT}) {
      const std::uint32_t bit = 1U << b;
      if ((m_buttonsReported & bit) == 0) {
        continue;
      }
      m_buttonsReported &= ~bit;
      if (m_grid != nullptr && m_grid->columns() > 0 && m_grid->rows() > 0) {
        (void)reportMouse(GHOSTTY_MOUSE_ACTION_RELEASE, b, m_pointerX, m_pointerY, modifiers());
      }
    }
    m_buttonsReported = 0;
  }

  float TerminalView::dragOvershoot() const {
    const float top = (kTopInset + padding()) * m_uiScale;
    const float bottom = top + static_cast<float>(viewRows()) * m_grid->cellHeight();
    return m_pointerY < top ? m_pointerY - top : std::max(0.0F, m_pointerY - bottom);
  }

  // Speed grows with the distance past the edge: 4 rows/s at the edge, 1 more per 2 px, at most 80 rows/s.
  void TerminalView::dragScrollTick() {
    const float overshoot = dragOvershoot();
    if (!std::holds_alternative<DragSelecting>(m_drag) || overshoot == 0.0F || m_grid == nullptr) {
      m_dragScroll.stop();
      m_dragScrollRows = 0.0F;
      return;
    }
    const float rowsPerSecond = std::min(4.0F + std::abs(overshoot) / 2.0F, 80.0F);
    m_dragScrollRows += rowsPerSecond * static_cast<float>(kDragScrollTick.count()) / 1000.0F;
    const float rows = std::floor(m_dragScrollRows);
    if (rows < 1.0F) {
      return;
    }
    m_dragScrollRows -= rows;
    stopScrollAnimation();
    const float cellH = m_grid->cellHeight();
    setScrollPx((std::round(m_scrollPx / cellH) + std::copysign(rows, overshoot)) * cellH);
    extendDrag(m_pointerX, m_pointerY);
  }

  void TerminalView::pointerMotion(float localX, float localY) {
    if (m_grid == nullptr || m_grid->columns() <= 0 || m_grid->rows() <= 0) {
      return;
    }
    m_pointerX = localX;
    m_pointerY = localY;
    updateLink((modifiers() & KeyMod::Ctrl) != 0);
    auto* drag = std::get_if<DragSelecting>(&m_drag);
    if (drag == nullptr) {
      const std::uint32_t mods = modifiers();
      const GhosttyPointCoordinate cell = cellAt(localX, localY);
      if ((mods & KeyMod::Shift) != 0 || (cell.x == m_motionCell.x && cell.y == m_motionCell.y)) {
        return;
      }
      GhosttyMouseButton held = GHOSTTY_MOUSE_BUTTON_UNKNOWN;
      for (const GhosttyMouseButton b : {GHOSTTY_MOUSE_BUTTON_LEFT, GHOSTTY_MOUSE_BUTTON_MIDDLE, GHOSTTY_MOUSE_BUTTON_RIGHT}) {
        if ((m_buttonsReported & (1U << b)) != 0) {
          held = b;
          break;
        }
      }
      if (reportMouse(GHOSTTY_MOUSE_ACTION_MOTION, held, localX, localY, mods)) {
        m_motionCell = cell;
      }
      return;
    }
    extendDrag(localX, localY);
    if (drag->moved && dragOvershoot() != 0.0F && !m_dragScroll.active()) {
      m_dragScroll.startRepeating(kDragScrollTick, [this] { dragScrollTick(); });
    }
  }

  void TerminalView::extendDrag(float localX, float localY) {
    auto* drag = std::get_if<DragSelecting>(&m_drag);
    const GhosttyPointCoordinate cell = cellAt(localX, localY);
    if (!drag->moved) {
      if (cell.x == drag->anchor.x && cell.y == drag->anchor.y) {
        return;
      }
      drag->link.reset(); // a press that reached another cell opens no link on release
      if (!dragStarted(localX, localY, drag->startX, drag->startY)) {
        return;
      }
      drag->moved = true;
      m_clicks.reset();
    }
    // Alt+drag selects a block (columns), as in kitty, foot and ghostty.
    const bool block = (modifiers() & KeyMod::Alt) != 0;
    const bool set = m_session.withTerminal([&](GhosttyTerminal t) {
      GhosttySelection selection{.rectangle = block};
      return t != nullptr
             && (drag->anchorRef != nullptr
                     ? ghostty_tracked_grid_ref_snapshot(drag->anchorRef.get(), &selection.start)
                     : ghostty_terminal_grid_ref(
                           t, {.tag = GHOSTTY_POINT_TAG_VIEWPORT, .value = {.coordinate = drag->anchor}},
                           &selection.start))
                    == GHOSTTY_SUCCESS
             && ghostty_terminal_grid_ref(t, {.tag = GHOSTTY_POINT_TAG_VIEWPORT, .value = {.coordinate = cell}},
                                          &selection.end)
                    == GHOSTTY_SUCCESS
             && ghostty_terminal_set(t, GHOSTTY_TERMINAL_OPT_SELECTION, &selection) == GHOSTTY_SUCCESS;
    });
    if (set) {
      scheduleRedraw(Redraw::All);
    }
  }

  bool TerminalView::reportMouse(GhosttyMouseAction action, GhosttyMouseButton button, float localX, float localY,
                                 std::uint32_t mods) {
    const bool tracking = m_session.withTerminal([&](GhosttyTerminal t) {
      bool on = false;
      if (t == nullptr || ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_MOUSE_TRACKING, &on) != GHOSTTY_SUCCESS || !on) {
        return false;
      }
      ghostty_mouse_encoder_set_from_terminal(m_mouseEncoder, t);
      return true;
    });
    if (!tracking) {
      return false;
    }
    // Device px: the encoder takes whole pixels, and only device px hold a whole cell (a logical cell is 21.33 at 1.5).
    const float s = m_deviceScale;
    auto px = [s](float v) { return static_cast<std::uint32_t>(std::max(0L, std::lround(v * s))); };
    const std::uint32_t left = px((kInset + padding()) * m_uiScale);
    const std::uint32_t top = px((kTopInset + padding()) * m_uiScale);
    const std::uint32_t cellW = std::max(1U, px(m_grid->cellWidth()));
    const std::uint32_t cellH = std::max(1U, px(m_grid->cellHeight()));
    auto size = GHOSTTY_INIT_SIZED(GhosttyMouseEncoderSize);
    size.screen_width = px(m_width);
    size.screen_height = px(m_height);
    size.cell_width = cellW;
    size.cell_height = cellH;
    size.padding_left = left;
    size.padding_top = top;
    auto rest = [](std::uint32_t total, std::uint32_t used) { return total > used ? total - used : 0U; };
    size.padding_right = rest(size.screen_width, left + cellW * static_cast<std::uint32_t>(m_grid->columns()));
    size.padding_bottom = rest(size.screen_height, top + cellH * static_cast<std::uint32_t>(viewRows()));
    ghostty_mouse_encoder_set(m_mouseEncoder, GHOSTTY_MOUSE_ENCODER_OPT_SIZE, &size);
    const bool anyPressed = m_buttonsReported != 0;
    ghostty_mouse_encoder_set(m_mouseEncoder, GHOSTTY_MOUSE_ENCODER_OPT_ANY_BUTTON_PRESSED, &anyPressed);
    ghostty_mouse_event_set_action(m_mouseEvent, action);
    if (button == GHOSTTY_MOUSE_BUTTON_UNKNOWN) {
      ghostty_mouse_event_clear_button(m_mouseEvent);
    } else {
      ghostty_mouse_event_set_button(m_mouseEvent, button);
    }
    ghostty_mouse_event_set_mods(m_mouseEvent, ghosttyMods(mods));
    // The encoder takes the cell from the pixel: move a pointer over a reordered (right-to-left) cell to its logical column.
    const GhosttyPointCoordinate cell = cellAt(localX, localY);
    localX += static_cast<float>(cell.x - m_grid->visualColumn(static_cast<int>(cell.y), cell.x)) * m_grid->cellWidth();
    // As in cellAt: a part-scrolled row sits above the top inset.
    const float within = m_scrollPx - static_cast<float>(m_viewRow) * m_grid->cellHeight();
    ghostty_mouse_event_set_position(m_mouseEvent, {.x = localX * s, .y = (localY + within) * s});
    std::uint8_t buf[64];
    std::size_t written = 0;
    if (ghostty_mouse_encoder_encode(m_mouseEncoder, m_mouseEvent, buf, sizeof(buf), &written) == GHOSTTY_SUCCESS
        && written > 0) {
      m_session.write({buf, written});
    }
    return true;
  }

  bool TerminalView::mouseTracking() {
    return m_session.withTerminal([](GhosttyTerminal t) {
      bool on = false;
      return t != nullptr && ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_MOUSE_TRACKING, &on) == GHOSTTY_SUCCESS && on;
    });
  }

  bool TerminalView::wheel(const InputArea::PointerData& d) {
    if (d.axis != PointerAxis::Vertical || m_grid == nullptr) {
      return false;
    }
    closeLinkLetters();
    m_wheelRemainder += d.axisSteps;
    const int notches = static_cast<int>(m_wheelRemainder);
    m_wheelRemainder -= static_cast<float>(notches);
    const int rowsPerNotch = m_settings.scrollRows;
    const float cellH = m_grid->cellHeight();
    const std::uint32_t mods = modifiers();
    if ((mods & KeyMod::Shift) == 0 && mouseTracking()) {
      // A finger sends one report per row of travel, so the program scrolls at the finger's pace; the rate-capped
      // detent steps would send about 12 a second.
      int reports = notches;
      if (d.axisSource == AxisSource::Finger) {
        m_reportPx += d.scrollDelta(cellH * rowsPerNotch);
        reports = static_cast<int>(m_reportPx / cellH);
        m_reportPx -= static_cast<float>(reports) * cellH;
      }
      const GhosttyMouseButton button = reports < 0 ? GHOSTTY_MOUSE_BUTTON_FOUR : GHOSTTY_MOUSE_BUTTON_FIVE;
      for (int i = 0; i < std::abs(reports); ++i) {
        reportMouse(GHOSTTY_MOUSE_ACTION_PRESS, button, m_pointerX, m_pointerY, mods);
      }
      return true;
    }
    // The alternate screen has no scrollback: with mode 1007 the wheel becomes arrow keys (less, man, vim).
    const auto alternate = m_session.withTerminal([&](GhosttyTerminal t) -> std::optional<std::string> {
      GhosttyTerminalScreen screen = GHOSTTY_TERMINAL_SCREEN_PRIMARY;
      GhosttyTerminalModeConfig alternateScroll{.mode = GHOSTTY_MODE_MOUSE_ALTERNATE_SCROLL, .value = false};
      GhosttyTerminalModeConfig cursorKeys{.mode = GHOSTTY_MODE_CURSOR_KEYS, .value = false};
      if (t == nullptr || ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_ACTIVE_SCREEN, &screen) != GHOSTTY_SUCCESS
          || screen != GHOSTTY_TERMINAL_SCREEN_ALTERNATE) {
        return std::nullopt;
      }
      std::string out;
      if (ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_MODE, &alternateScroll) == GHOSTTY_SUCCESS
          && alternateScroll.value) {
        ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_MODE, &cursorKeys);
        for (int i = 0; i < std::abs(notches) * rowsPerNotch; ++i) {
          out += cursorKeys.value ? "\x1bO" : "\x1b[";
          out += notches < 0 ? 'A' : 'B';
        }
      }
      return out;
    });
    if (alternate) {
      if (!alternate->empty()) {
        m_session.write({reinterpret_cast<const std::uint8_t*>(alternate->data()), alternate->size()});
      }
      return true;
    }
    if (d.axisSource == AxisSource::Finger) {
      if (m_scrollMotion != ScrollMotion::Finger) {
        stopScrollAnimation();
        m_fingerSpeed.clear();
      }
      m_scrollMotion = ScrollMotion::Finger;
      setScrollPx(m_scrollPx + d.scrollDelta(cellH * rowsPerNotch));
      m_fingerSpeed.push(m_scrollPx, d.time);
      return true;
    }
    if (notches != 0) {
      const float from = m_scrollMotion == ScrollMotion::Settling ? m_scrollTarget : std::round(m_scrollPx / cellH) * cellH;
      const float gain = m_wheelGain.next(static_cast<float>(notches), d.time);
      animateScroll(from + static_cast<float>(notches * rowsPerNotch) * cellH * gain, Tokens::springMove, 0.0F, true);
    }
    return true;
  }

  void TerminalView::scrollPage(int pages) {
    const float cellH = m_grid->cellHeight();
    const float from = m_scrollMotion == ScrollMotion::Settling ? m_scrollTarget : std::round(m_scrollPx / cellH) * cellH;
    const auto rows = static_cast<float>(std::max<std::size_t>(m_scrollState.len, 2) - 1);
    animateScroll(from + static_cast<float>(pages) * rows * cellH, Tokens::springMove, 0.0F, true);
  }

  void TerminalView::setScrollPx(float px) {
    const float cellH = m_grid->cellHeight();
    const float maxPx = static_cast<float>(m_scrollState.total - m_scrollState.len) * cellH;
    m_scrollPx = std::clamp(px, 0.0F, std::max(0.0F, maxPx));
    const auto row = static_cast<std::uint64_t>(m_scrollPx / cellH);
    if (row != m_viewRow) {
      m_viewRow = row;
      m_session.withTerminal([&](GhosttyTerminal t) {
        if (t != nullptr) {
          ghostty_terminal_scroll_viewport(
              t, {.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_ROW, .value = {.row = static_cast<std::size_t>(row)}});
        }
      });
      scheduleRedraw(Redraw::All);
    }
    placeGrid();
    if (m_scrollbar != nullptr) {
      m_scrollbar->update(static_cast<float>(m_scrollState.len) * cellH, static_cast<float>(m_scrollState.total) * cellH,
                          m_scrollPx);
    }
  }

  void TerminalView::stopScrollAnimation() {
    if (m_scrollAnim != 0 && m_area != nullptr && m_area->animationManager() != nullptr) {
      m_area->animationManager()->cancel(m_scrollAnim);
    }
    m_scrollAnim = 0;
    m_scrollMotion = ScrollMotion::Rest;
  }

  // Springs toward `target`, snapped to a whole row; a later wheel notch retargets the running spring.
  void TerminalView::animateScroll(float target, const Tokens::Spring& spring, float velocity, bool spatial) {
    const float cellH = m_grid->cellHeight();
    const float maxPx = static_cast<float>(m_scrollState.total - m_scrollState.len) * cellH;
    m_scrollTarget = std::clamp(std::round(target / cellH) * cellH, 0.0F, std::max(0.0F, maxPx));
    AnimationManager* animations = m_area != nullptr ? m_area->animationManager() : nullptr;
    m_scrollMotion = ScrollMotion::Settling;
    if (animations != nullptr) {
      m_scrollAnim = animations->drive(
          m_scrollAnim, m_scrollPx, m_scrollTarget, Style::spring(spring), [this](float v) { setScrollPx(v); },
          [this] {
            m_scrollAnim = 0;
            m_scrollMotion = ScrollMotion::Rest;
          },
          this, velocity, Unit::Px, spatial);
    }
    if (animations == nullptr || m_scrollAnim == 0) {
      m_scrollAnim = 0;
      setScrollPx(m_scrollTarget);
      m_scrollMotion = ScrollMotion::Rest;
    }
  }

  // Rulebook 7.7: the view glides on from the finger's velocity and comes to rest on a row. Reduced motion (7.8) and a
  // finger that rested settle on `close`, without velocity.
  void TerminalView::settleScroll() {
    const float velocity =
        static_cast<float>(m_fingerSpeed.velocity(InputClock::now)) / MotionService::instance().speed();
    if (AnimationManager* animations = m_area->animationManager(); animations != nullptr) {
      m_scrollAnim = animations->animateGlide(
          m_scrollPx, velocity,
          [this](float px) {
            setScrollPx(px);
            if (m_scrollPx != px) {
              stopScrollAnimation();
            }
          },
          [this] {
            m_scrollAnim = 0;
            animateScroll(m_scrollPx, Tokens::springMove, 0.0F, true);
          },
          this, m_grid->cellHeight());
    }
    if (m_scrollAnim != 0) {
      m_scrollMotion = ScrollMotion::Gliding;
      return;
    }
    animateScroll(m_scrollPx, Tokens::springClose, 0.0F, false);
  }

  bool TerminalView::selectAround(GhosttyPointCoordinate cell, int count) {
    const bool set = m_session.withTerminal([&](GhosttyTerminal t) {
      GhosttyGridRef ref{};
      GhosttySelection selection{};
      if (t == nullptr
          || ghostty_terminal_grid_ref(t, {.tag = GHOSTTY_POINT_TAG_VIEWPORT, .value = {.coordinate = cell}}, &ref)
                 != GHOSTTY_SUCCESS) {
        return false;
      }
      GhosttyResult result = GHOSTTY_NO_VALUE;
      if (count == 2) {
        auto options = GHOSTTY_INIT_SIZED(GhosttyTerminalSelectWordOptions);
        options.ref = ref;
        // An empty list selects with libghostty's own separators.
        glong separatorCount = 0;
        gunichar* separators = g_utf8_to_ucs4_fast(m_settings.wordSeparators.c_str(), -1, &separatorCount);
        options.boundary_codepoints = separators;
        options.boundary_codepoints_len = static_cast<std::size_t>(separatorCount);
        result = ghostty_terminal_select_word(t, &options, &selection);
        g_free(separators);
      } else {
        auto options = GHOSTTY_INIT_SIZED(GhosttyTerminalSelectLineOptions);
        options.ref = ref;
        result = ghostty_terminal_select_line(t, &options, &selection);
      }
      return result == GHOSTTY_SUCCESS
             && ghostty_terminal_set(t, GHOSTTY_TERMINAL_OPT_SELECTION, &selection) == GHOSTTY_SUCCESS;
    });
    if (set) {
      scheduleRedraw(Redraw::All);
    }
    return set;
  }

  std::optional<std::string> TerminalView::linkUnder(float sceneX, float sceneY) {
    float x = 0.0F;
    float y = 0.0F;
    Node::absolutePosition(m_area, x, y);
    auto link = linkAt(cellAt(sceneX - x, sceneY - y));
    return link ? std::optional(std::move(link->uri)) : std::nullopt;
  }

  void TerminalView::selectAll() {
    const bool set = m_session.withTerminal([](GhosttyTerminal t) {
      GhosttySelection selection{};
      return t != nullptr && ghostty_terminal_select_all(t, &selection) == GHOSTTY_SUCCESS
             && ghostty_terminal_set(t, GHOSTTY_TERMINAL_OPT_SELECTION, &selection) == GHOSTTY_SUCCESS;
    });
    if (set) {
      scheduleRedraw(Redraw::All);
    }
  }

  // A zero limit erases the retained history; the setting's limit applies again right after.
  void TerminalView::clearScrollback() {
    m_session.withHistoryMutation([](GhosttyTerminal t) {
      if (t != nullptr) {
        constexpr std::size_t kNone = 0;
        ghostty_terminal_set(t, GHOSTTY_TERMINAL_OPT_SCROLLBACK_MAX_BYTES, &kNone);
      }
    });
    applyTerminalSettings();
    scheduleRedraw(Redraw::All);
  }

  // A full reset (RIS) also drops the palette, cursor and scrollback limit: the settings apply again after it.
  void TerminalView::resetTerminal() {
    m_session.withHistoryMutation([](GhosttyTerminal t) {
      if (t != nullptr) {
        ghostty_terminal_reset(t);
      }
    });
    applyTerminalSettings();
    scheduleRedraw(Redraw::All);
  }

  void TerminalView::clearSelection() {
    m_session.withTerminal([](GhosttyTerminal t) {
      if (t != nullptr) {
        ghostty_terminal_set(t, GHOSTTY_TERMINAL_OPT_SELECTION, nullptr);
      }
    });
    scheduleRedraw(Redraw::All);
  }

  // Typing or pasting returns a scrolled-back view to the live screen.
  void TerminalView::scrollToBottom() {
    const bool moved = m_session.withTerminal([](GhosttyTerminal t) {
      bool active = true;
      return t != nullptr && ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_VIEWPORT_ACTIVE, &active) == GHOSTTY_SUCCESS
             && !active
             && ghostty_terminal_scroll_viewport(t, {.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_BOTTOM, .value = {}})
                    == GHOSTTY_SUCCESS;
    });
    if (moved) {
      scheduleRedraw(Redraw::All);
    }
  }

  // A program's notice: o=unfocused skips while the grid has focus; clicks and closes go back to the program on request.
  void TerminalView::programNotice(const Notice& notice) {
    if (!m_host.notify || (notice.when == Notice::When::Unfocused && m_focused)) {
      return;
    }
    const auto reply = [this, alive = std::weak_ptr<bool>(m_alive)](const std::string& bytes) {
      if (!alive.expired()) {
        m_session.writeReport({reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()});
      }
    };
    std::function<void(int)> activated;
    std::function<void()> closed;
    if (notice.report) {
      activated = [reply, key = notice.key](int button) { reply(Osc99Scanner::activatedReply(key, button)); };
    }
    if (notice.reportClose) {
      closed = [reply, key = notice.key] { reply(Osc99Scanner::closedReply(key)); };
    }
    notify(notice, std::move(activated), std::move(closed));
  }

  void TerminalView::notify(const Notice& notice, std::function<void(int)> activated, std::function<void()> closed) {
    m_host.notify(
        notice,
        makeNoticeClickHandler(
            m_alive, notice.focus,
            [this](const std::string& token) {
              // Resolve the current host at click time: the session may have moved to another window.
              if (m_host.focus) {
                m_host.focus(token);
              }
            },
            m_host.focusAfterClose, std::move(activated)),
        std::move(closed));
  }

  bool TerminalView::hasSelection() {
    return m_session.withTerminal([](GhosttyTerminal t) {
      GhosttySelection selection{};
      return t != nullptr && ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_SELECTION, &selection) == GHOSTTY_SUCCESS;
    });
  }

  std::string TerminalView::selectionText() {
    std::string text = m_session.withTerminal([&](GhosttyTerminal t) {
      GhosttySelection selection{};
      return t != nullptr && ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_SELECTION, &selection) == GHOSTTY_SUCCESS
                 ? formatText(t, &selection)
                 : std::string{};
    });
    m_session.historyRead();
    return text;
  }

  std::string TerminalView::scrollbackText() {
    std::string text =
        m_session.withTerminal([](GhosttyTerminal t) { return t != nullptr ? formatText(t, nullptr) : std::string(); });
    m_session.historyRead();
    return text;
  }

  std::string TerminalView::formatText(GhosttyTerminal t, const GhosttySelection* selection) {
    std::string text;
    GhosttyFormatter formatter = nullptr;
    if (ghostty_formatter_terminal_new(nullptr, &formatter, t) != GHOSTTY_SUCCESS) {
      return text;
    }
    const bool on = true;
    ghostty_formatter_set(formatter, GHOSTTY_FORMATTER_OPT_SELECTION, selection);
    ghostty_formatter_set(formatter, GHOSTTY_FORMATTER_OPT_UNWRAP, &on);
    ghostty_formatter_set(formatter, GHOSTTY_FORMATTER_OPT_TRIM, &on);
    std::uint8_t* ptr = nullptr;
    std::size_t len = 0;
    if (ghostty_formatter_format_alloc(formatter, nullptr, &ptr, &len) == GHOSTTY_SUCCESS) {
      text.assign(reinterpret_cast<const char*>(ptr), len);
      ghostty_free(nullptr, ptr, len);
    }
    ghostty_formatter_free(formatter);
    return text;
  }

  // Scrolls so the previous (-1) or next (+1) prompt is the top row; past the last prompt it goes to the bottom.
  void TerminalView::jumpPrompt(int direction) {
    const float cellH = m_grid->cellHeight();
    const float from = m_scrollMotion == ScrollMotion::Settling ? m_scrollTarget : std::round(m_scrollPx / cellH) * cellH;
    const auto top = static_cast<std::uint32_t>(std::lround(from / cellH));
    const std::optional<std::uint32_t> target = m_session.withCommands([&](GhosttyTerminal, const CommandIndex& index) {
      std::optional<std::uint32_t> best;
      for (const auto& entry : index.entries()) {
        const auto row = CommandIndex::row(entry.prompt.get(), GHOSTTY_POINT_TAG_SCREEN);
        if (row && (direction < 0 ? *row < top : *row > top) && (direction < 0 || !best)) {
          best = row;
        }
      }
      return best;
    });
    const float bottom = static_cast<float>(m_scrollState.total - m_scrollState.len) * cellH;
    if (target || direction > 0) {
      animateScroll(target ? static_cast<float>(*target) * cellH : bottom, Tokens::springMove, 0.0F, true);
    }
  }

  // The output of the last finished command (OSC 133 C up to the next prompt) goes on the clipboard.
  void TerminalView::copyLastOutput() {
    dropWordCopy();
    std::string text = lastOutputText();
    TextClipboard* clipboard = Input::textClipboard();
    if (!text.empty() && clipboard != nullptr) {
      clipboard->setClipboardText(std::move(text));
    }
  }

  std::string TerminalView::lastOutputText() {
    const auto columns = static_cast<std::uint16_t>(std::max(1, m_grid->columns()));
    const auto total = static_cast<std::uint32_t>(m_scrollState.total);
    std::string text = m_session.withCommands([&](GhosttyTerminal t, const CommandIndex& index) -> std::string {
      const auto& entries = index.entries();
      for (std::size_t i = entries.size(); i-- > 0;) {
        const CommandEntry& entry = entries[i];
        if (entry.phase != CommandEntry::Phase::Done || entry.output == nullptr) {
          continue;
        }
        const auto first = CommandIndex::row(entry.output.get(), GHOSTTY_POINT_TAG_SCREEN);
        const auto next =
            i + 1 < entries.size() ? CommandIndex::row(entries[i + 1].prompt.get(), GHOSTTY_POINT_TAG_SCREEN) : std::nullopt;
        const std::uint32_t end = next ? *next : total;
        GhosttySelection selection{};
        const GhosttyPoint last{.tag = GHOSTTY_POINT_TAG_SCREEN,
                                .value = {.coordinate = {.x = static_cast<std::uint16_t>(columns - 1), .y = end - 1}}};
        if (!first || end == 0 || end - 1 < *first
            || ghostty_tracked_grid_ref_snapshot(entry.output.get(), &selection.start) != GHOSTTY_SUCCESS
            || ghostty_terminal_grid_ref(t, last, &selection.end) != GHOSTTY_SUCCESS) {
          return {};
        }
        return formatText(t, &selection);
      }
      return {};
    });
    m_session.historyRead();
    return text;
  }

  std::string TerminalView::text(TextExtent extent) {
    switch (extent) {
    case TextExtent::All: return scrollbackText();
    case TextExtent::Selection: return selectionText();
    case TextExtent::LastOutput: return lastOutputText();
    case TextExtent::Screen: break;
    }
    return m_session.withTerminal([](GhosttyTerminal t) {
      std::uint16_t cols = 0;
      std::uint16_t rows = 0;
      GhosttySelection selection{};
      if (t == nullptr || ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_COLS, &cols) != GHOSTTY_SUCCESS
          || ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_ROWS, &rows) != GHOSTTY_SUCCESS || cols == 0 || rows == 0) {
        return std::string();
      }
      const GhosttyPoint first{.tag = GHOSTTY_POINT_TAG_ACTIVE, .value = {.coordinate = {.x = 0, .y = 0}}};
      const GhosttyPoint last{.tag = GHOSTTY_POINT_TAG_ACTIVE,
                              .value = {.coordinate = {.x = static_cast<std::uint16_t>(cols - 1), .y = rows - 1u}}};
      if (ghostty_terminal_grid_ref(t, first, &selection.start) != GHOSTTY_SUCCESS
          || ghostty_terminal_grid_ref(t, last, &selection.end) != GHOSTTY_SUCCESS) {
        return std::string();
      }
      return formatText(t, &selection);
    });
  }

  void TerminalView::sendText(const std::string& text, bool paste) {
    if (text.empty()) {
      return;
    }
    if (!paste) {
      m_session.write({reinterpret_cast<const std::uint8_t*>(text.data()), text.size()});
      return;
    }
    writePaste(text, bracketedPaste());
  }

  void TerminalView::copySelection() {
    dropWordCopy();
    TextClipboard* clipboard = Input::textClipboard();
    if (std::string text = selectionText(); !text.empty() && clipboard != nullptr) {
      clipboard->setClipboardText(std::move(text));
    }
  }

  // A finished selection always becomes the primary selection; copy-on-select also puts it on the clipboard.
  void TerminalView::publishSelection() {
    dropWordCopy();
    TextClipboard* clipboard = Input::textClipboard();
    std::string text = selectionText();
    if (text.empty() || clipboard == nullptr) {
      return;
    }
    if (m_settings.copyOnSelect) {
      clipboard->setClipboardText(text);
    }
    clipboard->setPrimaryText(std::move(text));
  }

  // A double-clicked word becomes the primary selection at once; its clipboard copy waits until no triple click can
  // replace it, so a triple click puts only the line on the clipboard.
  void TerminalView::publishWord() {
    dropWordCopy();
    TextClipboard* clipboard = Input::textClipboard();
    std::string text = selectionText();
    if (text.empty() || clipboard == nullptr) {
      return;
    }
    clipboard->setPrimaryText(text);
    if (m_settings.copyOnSelect) {
      m_wordCopy = std::move(text);
    }
  }

  void TerminalView::flushWordCopy() {
    m_wordCopyTimer.stop();
    std::string word = std::exchange(m_wordCopy, {});
    TextClipboard* clipboard = Input::textClipboard();
    if (!word.empty() && clipboard != nullptr && selectionText() == word) {
      clipboard->setClipboardText(std::move(word));
    }
  }

  void TerminalView::dropWordCopy() {
    m_wordCopyTimer.stop();
    m_wordCopy.clear();
  }

  void TerminalView::paste() {
    flushWordCopy();
    m_clicks.reset();
    if (TextClipboard* clipboard = Input::textClipboard(); clipboard != nullptr) {
      clipboard->requestClipboardText([this, alive = std::weak_ptr<bool>(m_alive)](std::optional<std::string> text) {
        if (!alive.expired() && text) {
          pasteText(*text);
        }
      });
    }
  }

  void TerminalView::pasteDrop(const std::string& mime, const std::string& data, DropReceipt done) {
    if (mime != uri::kUriListMime) {
      pasteText(data, std::move(done));
      return;
    }
    // Each file as one shell word: quoted only when it holds a character the shell treats specially.
    const auto word = [](std::string_view s) {
      const bool plain = !s.empty() && std::ranges::all_of(s, [](unsigned char c) {
        return std::isalnum(c) != 0 || std::string_view("_@%+=:,./-").find(static_cast<char>(c)) != std::string_view::npos;
      });
      return plain ? std::string(s) : StringUtils::shellQuote(s);
    };
    std::string text;
    for (std::size_t at = 0; at < data.size();) {
      const std::size_t end = std::min(data.find('\n', at), data.size());
      std::string_view line(data.data() + at, end - at);
      at = end + 1;
      if (line.ends_with('\r')) {
        line.remove_suffix(1);
      }
      if (line.empty() || line.starts_with('#')) {
        continue;
      }
      const std::string path = line.starts_with("file://") ? pathFromFileUri(line) : std::string();
      text += (text.empty() ? "" : " ") + word(path.empty() ? line : path); // a remote file stays a URI
    }
    pasteText(std::move(text), std::move(done));
  }

  void TerminalView::pasteText(std::string text, DropReceipt done) {
    if (text.empty()) return done(false);
    const bool bracketed = bracketedPaste();
    // A sheet makes no claim until the user confirms. Expired drops cannot paste later.
    if (!bracketed && text.find_first_of("\r\n") != std::string::npos && m_host.confirmPaste) {
      m_host.confirmPaste(text, [this, alive = std::weak_ptr<bool>(m_alive), text, done = std::move(done)](
                                bool confirmed) {
        if (!confirmed || alive.expired()) return done(false);
        if (done.take()) done(writePaste(text, false));
      });
      return;
    }
    if (done.take()) done(writePaste(std::move(text), bracketed));
  }

  bool TerminalView::bracketedPaste() {
    return m_session.withTerminal([](GhosttyTerminal t) {
      GhosttyTerminalModeConfig mode{.mode = GHOSTTY_MODE_BRACKETED_PASTE, .value = false};
      return t != nullptr && ghostty_terminal_get(t, GHOSTTY_TERMINAL_DATA_MODE, &mode) == GHOSTTY_SUCCESS && mode.value;
    });
  }

  bool TerminalView::writePaste(std::string text, bool bracketed) {
    std::size_t needed = 0;
    ghostty_paste_encode(text.data(), text.size(), bracketed, nullptr, 0, &needed);
    std::vector<std::uint8_t> buf(needed);
    std::size_t written = 0;
    if (ghostty_paste_encode(text.data(), text.size(), bracketed, buf.data(), buf.size(), &written)
            == GHOSTTY_SUCCESS
        && written > 0) {
      scrollToBottom();
      m_session.write({buf.data(), written});
      return true;
    }
    return false;
  }

  float TerminalView::cellWidth() const noexcept { return m_grid != nullptr ? m_grid->cellWidth() : 0.0F; }

  float TerminalView::cellHeight() const noexcept { return m_grid != nullptr ? m_grid->cellHeight() : 0.0F; }

} // namespace term
