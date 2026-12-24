#include "shell/setup/setup_keep_prompt.h"

#include "core/deferred_call.h"
#include "core/log.h"
#include "design_tokens.h"
#include "i18n/i18n.h"
#include "protocols/setup_layer.h"
#include "render/core/renderer.h"
#include "shell/setup/setup_words.h"
#include "ui/builders.h"
#include "ui/controls/alert.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"

#include <algorithm>
#include <ctime>
#include <linux/input-event-codes.h>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace setup {
  namespace {

    constexpr Logger kLog("setup");

    // The link moves before the helper lists the setup as switched.
    constexpr std::chrono::milliseconds kRetryAfter{500};
    constexpr int kTries = 20;

    // Room around the card for its shadow, and for the longest text with an error under it (logical px).
    constexpr float kMargin = 24.0F;
    constexpr float kTallest = 320.0F;

    class KeepPanel final : public Panel {
    public:
      explicit KeepPanel(KeepPrompt& prompt) : m_prompt(prompt) {}

      void create() override {
        const float scale = contentScale();
        auto root = ui::column({.align = FlexAlign::Center, .justify = FlexJustify::Center});
        root->addChild(ui::alertCard({
            .title = m_prompt.title(),
            .titleEllipsize = std::nullopt,
            .body = m_prompt.text(),
            .excerpt = {},
            .buttons =
                {{.text = i18n::tr("settings.setup.keep.undo"),
                  .variant = ButtonVariant::Default,
                  .onClick = [this] { m_prompt.undo(); }},
                 {.text = i18n::tr("settings.setup.keep.keep"),
                  .variant = ButtonVariant::Primary,
                  .onClick = [this] { m_prompt.keep(); }}},
            .defaultIndex = 1,
            .defaultButton = &m_keep,
            .bodyLabel = &m_text,
            .titleLabel = &m_title,
            .scale = scale,
            .footerButtons = true,
        }));
        if (m_animations != nullptr) {
          root->setAnimationManager(m_animations);
        }
        m_root = root.get();
        setRoot(std::move(root));
      }

      void onClose() override {
        m_root = nullptr;
        m_text = nullptr;
        m_title = nullptr;
        m_keep = nullptr;
        clearReleasedRoot();
      }

      [[nodiscard]] float preferredWidth() const override {
        return scaled(Tokens::componentDialogAlertWidth + 2.0F * kMargin);
      }
      [[nodiscard]] float preferredHeight() const override { return scaled(kTallest + 2.0F * kMargin); }
      [[nodiscard]] bool hasDecoration() const override { return false; }
      [[nodiscard]] bool isPersistent() const noexcept override { return true; }
      [[nodiscard]] LayerShellLayer layer() const override { return LayerShellLayer::Overlay; }
      [[nodiscard]] LayerShellKeyboard keyboardMode() const override { return LayerShellKeyboard::Exclusive; }
      [[nodiscard]] std::string panelScreenPosition() const override { return "center"; }
      [[nodiscard]] InputArea* initialFocusArea() const override {
        return m_keep != nullptr ? m_keep->inputArea() : nullptr;
      }
      // Only an answer closes it.
      [[nodiscard]] bool handleGlobalKey(std::uint32_t sym, std::uint32_t, bool, bool) override {
        return sym == XKB_KEY_Escape;
      }

    private:
      void doLayout(Renderer& renderer, float width, float height) override {
        if (m_root != nullptr) {
          m_root->setSize(width, height);
          m_root->layout(renderer);
        }
      }

      void doUpdate(Renderer& /*renderer*/) override {
        // A newer setup may wait while the dialog is up.
        if (m_title != nullptr) {
          m_title->setText(m_prompt.title());
        }
        if (m_text != nullptr) {
          m_text->setText(m_prompt.text());
        }
      }

      KeepPrompt& m_prompt;
      Node* m_root = nullptr;
      Label* m_text = nullptr;
      Label* m_title = nullptr;
      Button* m_keep = nullptr;
    };

  } // namespace

  KeepPrompt::KeepPrompt(DirectoryWatcher& dirs, Host host) : m_dirs(dirs), m_host(std::move(host)) {}

  KeepPrompt::~KeepPrompt() { unwatch(); }

  std::unique_ptr<Panel> KeepPrompt::makePanel() { return std::make_unique<KeepPanel>(*this); }

  void KeepPrompt::sync() {
    const std::filesystem::path current = setup_layer::file("shell").parent_path();
    std::error_code error;
    const std::filesystem::path link = current.empty() ? current : std::filesystem::read_symlink(current, error);
    if (error || link.empty()) {
      m_link.clear();
      if (m_entry.has_value() && !m_busy) {
        m_host.settled(false);
      }
      hide();
      return;
    }
    if (link == m_link) {
      return;
    }
    m_link = link;
    m_tries = 0;
    ask();
  }

  void KeepPrompt::ask() {
    m_client.list([this](Result<std::vector<Entry>> entries) { listed(entries); });
  }

  void KeepPrompt::retry() {
    if (++m_tries <= kTries) {
      m_retry.start(kRetryAfter, [this] { ask(); });
    }
  }

  void KeepPrompt::listed(const Result<std::vector<Entry>>& entries) {
    if (m_busy) {
      return; // the answer that is on its way says what became of the setup
    }
    if (!entries.has_value()) {
      kLog.warn("cannot list the setups: {}", entries.error().message);
      retry();
      return;
    }
    const auto current = std::ranges::find_if(*entries, &Entry::current);
    if (current == entries->end()) {
      retry();
      return;
    }
    if (current->state != State::Switched) {
      // Undone by its timer, or answered elsewhere, while the question stood.
      if (m_entry.has_value()) {
        m_host.settled(current->state == State::Kept && current->number == m_entry->number);
      }
      hide();
      return;
    }
    show(*current);
  }

  void KeepPrompt::show(const Entry& entry) {
    if (!m_entry.has_value() || m_entry->number != entry.number) {
      m_error.clear();
      m_busy = false;
      watch(entry);
    }
    m_entry = entry;
    if (entry.deadline.has_value()) {
      m_tick.startRepeating(std::chrono::seconds(1), [this] { tick(); });
    } else {
      m_tick.stop();
    }
    if (m_host.isOpen()) {
      m_host.refresh();
    } else {
      m_host.open();
    }
  }

  void KeepPrompt::watch(const Entry& entry) {
    unwatch();
    const std::filesystem::path setups = setup_layer::file("shell").parent_path().parent_path();
    m_watch = m_dirs.watch(
        setups / std::to_string(entry.number),
        [this](DirectoryWatcher::Event event, const std::string& name, const std::string& newName) {
          if (name == "state" || newName == "state" || event == DirectoryWatcher::Event::Gone
              || event == DirectoryWatcher::Event::Overflow) {
            m_tries = 0;
            ask();
          }
        }
    );
  }

  void KeepPrompt::unwatch() {
    if (m_watch.has_value()) {
      m_dirs.unwatch(*m_watch);
      m_watch.reset();
    }
  }

  void KeepPrompt::hide() {
    unwatch();
    m_tick.stop();
    m_retry.stop();
    m_entry.reset();
    m_error.clear();
    m_busy = false;
    if (m_host.isOpen()) {
      m_host.close();
    }
  }

  long KeepPrompt::secondsLeft() const {
    if (!m_entry.has_value() || !m_entry->deadline.has_value()) {
      return 0;
    }
    return static_cast<long>(std::max<std::int64_t>(0, *m_entry->deadline - std::time(nullptr)));
  }

  void KeepPrompt::tick() {
    if (m_host.isOpen()) {
      m_host.refresh();
    } else {
      m_host.open();
    }
    // Time is up: the helper undoes it, which this list then shows.
    if (secondsLeft() == 0) {
      m_tick.stop();
      m_tries = 0;
      retry();
    }
  }

  std::string KeepPrompt::title() const { return m_entry.has_value() ? keepTitle(*m_entry) : std::string{}; }

  std::string KeepPrompt::text() const {
    if (!m_entry.has_value()) {
      return {};
    }
    std::string out = keepText(*m_entry, secondsLeft());
    if (!m_error.empty()) {
      out += "\n\n" + m_error;
    }
    return out;
  }

  void KeepPrompt::keep() {
    if (m_busy) {
      return;
    }
    m_busy = true;
    m_client.keep([this](Result<StepList> result) {
      if (result.has_value()) {
        m_host.kept(std::move(*result));
        answered({});
      } else {
        answered(std::unexpected(result.error()));
      }
    });
  }

  void KeepPrompt::undo() {
    if (m_busy) {
      return;
    }
    m_busy = true;
    m_client.undo([this](Result<void> result) {
      if (result.has_value()) {
        m_host.settled(false);
      }
      answered(result);
    });
  }

  void KeepPrompt::answered(const Result<void>& result) {
    m_busy = false;
    if (result.has_value()) {
      // Deferred: closing destroys the button that asked.
      hide();
      return;
    }
    m_error = errorText(result.error());
    m_host.refresh();
    m_tries = 0;
    ask(); // it may have been answered elsewhere
  }

} // namespace setup
