#pragma once

#include "app/desk_app.h"
#include "calculator/calculation_wire.h"
#include "calculator_history.h"
#include "dbus/name_owner_watch.h"
#include "ui/controls/virtual_list_view.h"

#include <sdbus-c++/sdbus-c++.h>

class Button;
class Flex;
class Input;
class Label;

class CalculatorApp final : public DeskApp, private VirtualListAdapter {
public:
  CalculatorApp();
  ~CalculatorApp() override;

private:
  enum class Layer : std::uint8_t { Basic, Scientific, Integer };
  enum class Sheet : std::uint8_t { None, History, Units, Bits };

  void startup() override;
  AppWindow& createWindow() override;
  void windowClosed(AppWindow& window) override;

  void registerCommands();
  void inputChanged();
  void rememberSelection();
  void prepareInsert(char first);
  void insertHexDigit(char digit);
  void cancelOpenCommit();
  [[nodiscard]] bool integerKeypad() const;
  void updateTape();
  void clear();
  void insert(std::string text);
  void deleteBack();
  void negate();
  void parentheses();
  void cycleLayer();
  void resizePreset();
  void settingsChanged();
  void submit(bool commit);
  void cancel();
  void copyResult();
  void paste();
  void recall(int offset);
  void useHistory(const CalculatorHistory::Entry& entry, bool expression);
  void useUnit(std::string_view unit);
  void filterHistory();
  void setSheet(Sheet sheet);
  void updateReadout();
  void maybeRefreshRates();
  void rebuildView();

  [[nodiscard]] std::unique_ptr<Node> buildContent(Renderer& renderer, float width, float height);
  void buildPad(Flex& parent, Layer layer, float scale, bool hasLayerKey);
  std::unique_ptr<Node> buildHistory(float scale, bool sheet);
  std::unique_ptr<Node> buildPicker(float scale, Sheet sheet);
  void focusExpression();

  [[nodiscard]] std::size_t itemCount() const override { return m_visibleHistory.size(); }
  [[nodiscard]] std::uint64_t itemKey(std::size_t index) const override { return m_visibleHistory[index]->id; }
  [[nodiscard]] std::uint64_t itemRevision(std::size_t index) const override { return (m_visibleHistory[index]->pinned ? 1U : 0U) + 2U * m_sections[index]; }
  [[nodiscard]] float measureItem(Renderer&, std::size_t, float) override;
  std::unique_ptr<Node> createItem() override;
  void bindItem(Renderer&, Node& node, std::size_t index, float width, bool hovered) override;

  CalculatorHistory m_history;
  std::vector<std::shared_ptr<const CalculatorHistory::Entry>> m_visibleHistory;
  std::vector<unsigned> m_sections;
  std::string m_historyFilter;
  std::size_t m_recalled = 0;
  desk_calc::Request m_draft;
  std::string m_draftSeed;
  std::size_t m_draftAnchor = 0;
  std::size_t m_draftCaret = 0;
  Button* m_angle = nullptr;
  Button* m_word = nullptr;
  Button* m_sign = nullptr;
  Button* m_tape = nullptr;
  Label* m_tapeValue = nullptr;
  Button* m_ops = nullptr;
  Flex* m_settings = nullptr;
  Flex* m_alternatives = nullptr;
  Input* m_search = nullptr;
  AppWindow* m_window = nullptr;
  Input* m_input = nullptr;
  Label* m_preview = nullptr;
  Label* m_expressionHint = nullptr;
  Label* m_note = nullptr;
  Label* m_bases = nullptr;
  Label* m_readoutTitle = nullptr;
  std::array<Button*, 2> m_conversion{};
  VirtualListView* m_list = nullptr;
  Button* m_bits = nullptr;
  float m_scale = 1.0F;
  int m_layout = 1;
  Layer m_compact = Layer::Basic;
  Layer m_extra = Layer::Scientific;
  Sheet m_sheet = Sheet::None;
  int m_second = 0;
  desk_calc::Request m_request{.angle = desk_calc::Angle::Degrees};
  desk_calc::Result m_result;
  std::string m_text;
  std::string m_memory;
  std::size_t m_caret = 0;
  std::size_t m_anchor = 0;
  std::uint64_t m_generation = 0;
  // The sequence of a commit the shell may still hold, until its reply or a Cancel.
  std::uint64_t m_openCommit = 0;
  // The start of the expression that continues an integer result; integer arithmetic holds while the text keeps it.
  std::string m_integerSeed;
  bool m_committing = false;
  bool m_committed = false;
  bool m_addMemory = false;
  bool m_calculatorPresent = false;
  bool m_showing = false;
  sdbus::PendingAsyncCall m_call;
  sdbus::PendingAsyncCall m_rateCall;
  std::chrono::steady_clock::time_point m_lastRefresh{};
  std::unique_ptr<sdbus::IProxy> m_proxy;
  NameOwnerWatch m_shellWatch;
};
