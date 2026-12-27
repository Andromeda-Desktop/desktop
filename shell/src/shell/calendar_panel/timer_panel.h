#pragma once

#include "shell/calendar_panel/timer_card.h"
#include "shell/panel/panel.h"

#include <cstdint>
#include <memory>

class CalendarService;
class ConfigService;
class CountdownService;
class Flex;
class Label;
class Node;

// The timers under their pill in the bar: the card the calendar has too, then what is next today, since the pill of the
// timers stands where the next event would, and the keys. It closes with the last timer.
class TimerPanel final : public Panel {
public:
  TimerPanel(ConfigService& config, CountdownService& timers, CalendarService* calendar);
  ~TimerPanel() override;

  void create() override;
  void onOpen(std::string_view context) override;
  void onClose() override;
  [[nodiscard]] OutputPolicy outputPolicy() const override { return OutputPolicy::FollowTrigger; }
  [[nodiscard]] LayerShellKeyboard keyboardMode() const override { return LayerShellKeyboard::Exclusive; }
  // Space pauses the next to end, plus gives it a minute, Delete stops it.
  [[nodiscard]] bool handleGlobalKey(std::uint32_t sym, std::uint32_t modifiers, bool pressed, bool preedit) override;

  [[nodiscard]] float preferredWidth() const override;
  [[nodiscard]] float preferredHeight() const override; // the maximum; it fits its rows
  [[nodiscard]] bool fitsContentHeight() const noexcept override { return true; }
  [[nodiscard]] float measureContentHeight(Renderer& renderer, float contentWidth) override;
  [[nodiscard]] float contentPadding() const noexcept override;

private:
  void doLayout(Renderer& renderer, float width, float height) override;
  void doUpdate(Renderer& renderer) override;
  void sync();

  ConfigService& m_config;
  CountdownService& m_timers;
  CalendarService* m_calendar = nullptr;
  TimerCard m_card;
  Flex* m_column = nullptr;
  Node* m_nextRule = nullptr;
  Flex* m_nextRow = nullptr;
  Label* m_nextEvent = nullptr;
  Label* m_nextTime = nullptr;
  Node* m_keysRule = nullptr;
  Flex* m_keysRow = nullptr;
  Flex* m_pauseKey = nullptr;
  Label* m_pauseWord = nullptr;
  bool m_open = false;
  bool m_had = false; // a timer was there since it opened
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
