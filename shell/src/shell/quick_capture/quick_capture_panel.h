#pragma once

#include "notes/capture.h"
#include "notes/phrase.h"
#include "shell/panel/panel.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class Button;
class CaptureField;
class ConfigService;
class Flex;
class Glyph;
class Label;
class NotesService;
class Toggle;

// Quick capture (§9.17): a note line typed from anywhere. Enter writes it into the note picked below; what was not
// saved is here again at the next opening.
class QuickCapturePanel final : public Panel {
public:
  QuickCapturePanel(NotesService& notes, ConfigService& config);
  ~QuickCapturePanel() override;

  void create() override;
  void onOpen(std::string_view context) override;
  void onClose() override;

  [[nodiscard]] float preferredWidth() const override;
  [[nodiscard]] float preferredHeight() const override;
  [[nodiscard]] bool fitsContentHeight() const noexcept override { return true; }
  [[nodiscard]] float centerTopInset() const noexcept override;
  [[nodiscard]] float measureContentHeight(Renderer& renderer, float contentWidth) override;
  [[nodiscard]] bool padsContent() const noexcept override { return false; }
  [[nodiscard]] std::string panelScreenPosition() const override { return "center"; }
  [[nodiscard]] LayerShellLayer layer() const override { return LayerShellLayer::Overlay; }
  [[nodiscard]] LayerShellKeyboard keyboardMode() const override { return LayerShellKeyboard::Exclusive; }
  [[nodiscard]] InputArea* initialFocusArea() const override;
  [[nodiscard]] bool handleGlobalKey(std::uint32_t sym, std::uint32_t modifiers, bool pressed, bool preedit) override;

private:
  enum class Kind : std::uint8_t { Last, Today, New };

  void doLayout(Renderer& renderer, float width, float height) override;
  void doUpdate(Renderer& renderer) override;
  // A type line's height on screen, which the user's text size changes.
  [[nodiscard]] float textLine(float line) const;
  // Sizes the field to its text, at most `most` high; returns that height.
  float fitField(Renderer& renderer, float width, float most);
  // Shows the hints that fit whole in `width`, from the left.
  void fitHints(Renderer& renderer, float width);
  // The time row and the hints in inks that read on the panel's glass.
  void applyInk();
  void onChanged(const std::string& text);
  void readPhrase();
  void showInfo();
  void showChips();
  void pick(std::size_t chip);
  void focusField();
  void askTargets();
  void save();
  // The write of `sent` ended: `failed` when the note was not written.
  void written(std::optional<desk::notes::Failure> failed, const std::string& sent, bool sameOpening);
  [[nodiscard]] bool keyPoint() const;

  NotesService& m_notes;
  ConfigService& m_config;
  // Kept while closed: the text not saved, its phrases turned back into words, and why it was not saved.
  std::string m_text;
  std::vector<desk::notes::Range> m_plain;
  std::optional<desk::notes::Failure> m_failed;
  bool m_saving = false;

  // One opening.
  desk::notes::PhraseWords m_words;
  desk::notes::Clock m_clock;
  std::optional<desk::notes::Phrase> m_phrase;
  std::optional<desk::notes::CaptureTargets> m_targets;
  std::vector<Kind> m_chips;
  std::size_t m_picked = 0;
  bool m_submitPending = false;
  bool m_holds = false;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  std::shared_ptr<int> m_opening;

  Flex* m_root = nullptr;
  CaptureField* m_field = nullptr;
  Glyph* m_clockGlyph = nullptr;
  Label* m_when = nullptr;
  Label* m_reminds = nullptr;
  Label* m_error = nullptr;
  Flex* m_hintRow = nullptr;
  std::vector<Label*> m_hints;
  Flex* m_chipRow = nullptr;
  std::vector<Button*> m_chipButtons;
  Toggle* m_keyToggle = nullptr;
};
