#include "chrome/quit_confirm.h"

#include "core/color.h"
#include "output/screens.h"
#include "policy/global_shortcuts_part.h"
#include "policy/input_capture_part.h"
#include "policy/policy_context.h"
#include "policy/server_requests.h"
#include "scene/border_rect.h"
#include "scene/text_buffer.h"
#include "settings/appearance_settings.h"
#include "wlr.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <string>
#include <string_view>

namespace {

  constexpr int kPadding = 22;
  constexpr int kBorderWidth = 2;
  constexpr int kDefaultMaxWidth = 800;
  constexpr int kAbsMaxWidth = 960;
  constexpr int kMargin = 24;

} // namespace

namespace andromeda {

  QuitConfirm::QuitConfirm(const PolicyContext& context, wlr_scene_tree* parent)
      : m_context(context), m_parent(parent) {}

  QuitConfirm::~QuitConfirm() { destroyTree(); }

  void QuitConfirm::show(Kind kind) {
    if (InputCapturePart* capture = m_context.above.inputCapture.get(); capture != nullptr && capture->active()) {
      capture->suspend();
    }
    if (GlobalShortcutsPart* shortcuts = m_context.above.globalShortcuts.get(); shortcuts != nullptr) {
      // Another page replacing an approval refuses that approval.
      if (visible() && m_kind == Kind::GlobalShortcuts && kind != Kind::GlobalShortcuts) {
        shortcuts->denyApproval();
      }
      shortcuts->suspend();
    }
    m_kind = kind;
    m_guard.asked(ConsentGuard::Clock::now());
    // Above the still of a screenshot, which would hide the question and leave its keys. A lock raises its own tree again.
    wlr_scene_node_raise_to_top(&m_parent->node);
    render();
  }

  bool QuitConfirm::takesYes() {
    if (m_kind == Kind::SessionQuit) {
      return true;
    }
    const wlr_output* output = m_context.model.screens.preferred();
    return m_guard.takesYes(ConsentGuard::Clock::now(), output != nullptr && output->enabled);
  }

  void QuitConfirm::showInputEmulation(std::string_view application) {
    m_application = application;
    show(Kind::InputEmulation);
  }

  void QuitConfirm::showInputCapture(std::string_view application, uint32_t persistMode) {
    m_application = application;
    m_inputCapturePersistMode = persistMode;
    show(Kind::InputCapture);
  }

  void QuitConfirm::showRemoteInput(std::string_view application, uint32_t persistMode, bool clipboard) {
    m_application = application;
    m_inputCapturePersistMode = persistMode;
    m_remoteClipboard = clipboard;
    show(Kind::RemoteInput);
  }

  void QuitConfirm::showLayerShell(std::string_view application) {
    m_application = application;
    show(Kind::LayerShell);
  }

  void QuitConfirm::showGlobalShortcuts(
      std::string_view application, std::vector<std::string> rows, size_t page, size_t pages
  ) {
    m_application = application;
    m_rows = std::move(rows);
    m_page = page;
    m_pages = pages;
    show(Kind::GlobalShortcuts);
  }

  void QuitConfirm::destroyTree() {
    if (m_tree != nullptr) {
      m_shadow.reset();
      wlr_scene_node_destroy(&m_tree->node);
      m_tree = nullptr;
    }
  }

  void QuitConfirm::hide() {
    if (m_tree == nullptr) {
      return;
    }
    destroyTree();
    m_context.requests.confirmationHidden(m_kind == Kind::GlobalShortcuts);
  }

  void QuitConfirm::relayout() {
    if (m_tree != nullptr) {
      render();
    }
  }

  void QuitConfirm::render() {
    destroyTree();

    // Determine output scale and dimensions.
    wlr_output* output = m_context.model.screens.preferred();
    double scale = 1.0;
    int outputLogicalWidth = 0;
    wlr_box outputBox{};
    bool haveOutput = false;
    if (output != nullptr) {
      scale = rasterScale(output);
      wlr_output_layout_get_box(m_context.model.screens.layout(), output, &outputBox);
      outputLogicalWidth = outputBox.width;
      haveOutput = true;
    }

    int maxTextWidth = kDefaultMaxWidth;
    if (outputLogicalWidth > 0) {
      maxTextWidth = std::min(outputLogicalWidth - 80, kAbsMaxWidth);
      maxTextWidth = std::max(maxTextWidth, 200);
    }

    const auto& colors = colorSettings();
    const auto& accent = m_kind == Kind::SessionQuit ? colors.error : colors.warning;
    const std::string headingColor = rgbaHex(accent);
    const std::string textColor = rgbaHex(colors.textPrimary);

    const std::string_view heading = m_kind == Kind::GlobalShortcuts ? "Allow global shortcuts?"
        : m_kind == Kind::InputCapture                            ? "Allow input capture?"
        : m_kind == Kind::RemoteInput                             ? "Allow remote control?"
        : m_kind == Kind::InputEmulation                          ? "Allow desktop control?"
        : m_kind == Kind::LayerShell                              ? "Allow screen overlay?"
        : m_kind == Kind::SessionQuit                             ? "Quit Andromeda?"
                                                                  : "Allow screencast target changes?";
    std::string_view captureChoices = m_kind == Kind::RemoteInput ? "Enter allows this control session.\n"
                                                                    "Any other key or click denies it."
                                                                  : "Enter allows this capture session.\n"
                                                                    "Any other key or click denies it.";
    if (m_inputCapturePersistMode == 1) {
      captureChoices = "Enter allows once.\n"
                       "R remembers approval while the application runs.\n"
                       "Any other key or click denies it.";
    } else if (m_inputCapturePersistMode == 2) {
      captureChoices = "Enter allows once.\n"
                       "R remembers approval until you revoke it.\n"
                       "Any other key or click denies it.";
    }
    std::string shortcutRows;
    for (const std::string& row : m_rows) {
      shortcutRows += "  " + row + "\n";
    }
    const bool lastPage = m_page + 1 >= m_pages;
    const std::string detail = m_kind == Kind::GlobalShortcuts
        ? std::format(
              "'{}' wants keys that work while other apps have focus.\n"
              "The application name is supplied by the requester.\n\n"
              "{}{}\n"
              "{}\n"
              "Any other key or click denies it.",
              m_application, shortcutRows, m_pages > 1 ? std::format("\nPage {} of {}\n", m_page + 1, m_pages) : "",
              lastPage ? "Enter allows these shortcuts." : "Enter shows the next page."
          )
        : m_kind == Kind::InputCapture
        ? std::format(
              "A client requesting capture for '{}' wants to send your input to another application.\n"
              "The application label is supplied by the requester.\n\n"
              "{}\n\n"
              "Press Ctrl+Alt+Escape to stop capture and restore local control.",
              m_application, captureChoices
          )
        : m_kind == Kind::RemoteInput
        ? std::format(
              "'{}' wants to control your keyboard and pointer{}.\n"
              "The application label is supplied by the requester.\n\n"
              "{}\n\n"
              "Locking the screen stops control.",
              m_application, m_remoteClipboard ? ", and to read and set your clipboard" : "", captureChoices
          )
        : m_kind == Kind::InputEmulation
        ? std::format(
              "An X11 application claiming to be '{}' wants to control your pointer and keyboard.\n"
              "Enter allows it for this Andromeda session; any other key or click denies it.",
              m_application
          )
        : m_kind == Kind::LayerShell
        ? std::format(
              "The sandboxed app '{}' wants to draw above other windows, including fullscreen games.\n"
              "Enter allows it for this Andromeda session.\n"
              "R remembers approval until you revoke it.\n"
              "Any other key or click denies it.",
              m_application
          )
        : m_kind == Kind::SessionQuit
        ? "Enter confirms; any other key or click cancels"
        : "This can reveal another window or screen. Enter confirms; any other key or click cancels";
    std::string markup =
        std::format("<span size='14pt' weight='bold' foreground='{}'>{}</span>", headingColor, heading);
    markup += std::format(
        "{}<span foreground='{}'>{}</span>",
        m_kind == Kind::InputCapture || m_kind == Kind::RemoteInput || m_kind == Kind::GlobalShortcuts ? "\n\n"
                                                                                                         : "\n",
        textColor,
        escapeMarkup(detail)
    );
    TextBufferResult rendered = renderTextBuffer({
        .markup = std::move(markup),
        .font = "monospace 11",
        .maxWidth = maxTextWidth,
        .padding = kPadding,
        .scale = scale,
        .bgR = 0.0,
        .bgG = 0.0,
        .bgB = 0.0,
        .bgA = 0.0,
    });
    if (rendered.buffer == nullptr) {
      return;
    }

    m_tree = wlr_scene_tree_create(m_parent);

    // Shadow, colored border, rounded panel, then text.
    const int cornerRadius = appearanceSettings().cornerRadius;
    m_shadow.update(m_tree, rendered.logicalWidth, rendered.logicalHeight, kBorderWidth, cornerRadius);

    float borderColor[4]{};
    premultiplied(borderColor, accent, 1.0F);
    wlr_scene_border* panelBorder = wlr_scene_border_create(m_tree, borderColor, borderColor);
    applyBorderGeometry(
        panelBorder, makeBorderRing(rendered.logicalWidth, rendered.logicalHeight, cornerRadius, kBorderWidth, 0),
        kBorderWidth, 0
    );

    float panelColor[4]{};
    premultiplied(panelColor, colors.background, 1.0F);
    wlr_scene_rect* panelRect =
        wlr_scene_rect_create(m_tree, rendered.logicalWidth, rendered.logicalHeight, panelColor);
    wlr_scene_rect_set_corner_radius(panelRect, nestedRadius(cornerRadius, kBorderWidth));
    (void)panelRect;

    // Clicks pass through: the click-cancel is global in Cursor::handleButton.
    addTextNode(m_tree, rendered);

    // Position: centered on both axes of the preferred output.
    if (haveOutput) {
      const int x = outputBox.x + (outputBox.width - rendered.logicalWidth) / 2;
      const int y = outputBox.y + (outputBox.height - rendered.logicalHeight) / 2;
      wlr_scene_node_set_position(&m_tree->node, x, y);
    } else {
      wlr_scene_node_set_position(&m_tree->node, kMargin, kMargin);
    }
  }

} // namespace andromeda
