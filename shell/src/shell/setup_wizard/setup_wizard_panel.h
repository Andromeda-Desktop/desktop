#pragma once

#include "core/timer_manager.h"
#include "shell/panel/panel.h"
#include "shell/setup_wizard/first_start_state.h"
#include "ui/controls/flex.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

class BiometricEnrollment;
class ConfigService;
class Button;
class CountdownRingNode;
class Flex;
class Glyph;
class Image;
class Label;
class LinkService;
class Node;
class ScrollView;
class Select;
class SettingsControl;
class SetupWizardImport;
class ShellWaylandConnection;
class TimeDateService;
class SoftwareUpdateService;
class SystemBus;
class Toggle;
class WaylandConnection;

namespace sdbus {
  class IProxy;
}

namespace setup {
  class Folder;
  class Steps;
}

class SetupWizardPanel : public Panel {
public:
  // `updates` creates the shared update client on first use (nullptr without a session bus).
  SetupWizardPanel(ConfigService* config, ShellWaylandConnection* wayland, LinkService* link, SystemBus* systemBus,
                   std::function<SoftwareUpdateService*()> updates);
  ~SetupWizardPanel() override;

  void create() override;
  void onOpen(std::string_view context) override;
  void onClose() override;
  [[nodiscard]] bool handleGlobalKey(std::uint32_t sym, std::uint32_t modifiers, bool pressed, bool preedit) override;
  void scrollFocusedInputIntoView(InputArea* area) override;

  [[nodiscard]] float preferredWidth() const override { return scaled(640.0F); }
  [[nodiscard]] float preferredHeight() const override { return scaled(560.0F); }
  [[nodiscard]] bool hasDecoration() const override { return true; }
  [[nodiscard]] bool padsContent() const noexcept override { return false; }
  [[nodiscard]] LayerShellKeyboard keyboardMode() const override { return LayerShellKeyboard::OnDemand; }
  // Opened again while it is stepping aside, onOpen must still run: the card is shown once more.
  [[nodiscard]] bool isContextActive(std::string_view context) const override {
    return context.empty() && m_firstStart != first_start::State::Aside && m_firstStart != first_start::State::Prompted;
  }

  static bool isFirstRun(const ConfigService& config);
  // The folder an import of it takes over; it outlives the wizard.
  void setSetupFolder(setup::Folder& folder) { m_setupFolder = &folder; }
  // What runs after an imported setup is kept; the last page shows it.
  void setSetupSteps(setup::Steps& steps) { m_setupSteps = &steps; }
  [[nodiscard]] bool showsSetupSteps() const noexcept { return m_root != nullptr && m_step == kPageCount - 1; }
  void onSetupStepsChanged();
  // The update client changed (a check started or finished).
  void onSoftwareUpdateChanged();
  // The Settings window closed, or did not open.
  void onSettingsGone();
  // A password prompt is about to take the wizard's place; the wizard comes back at the same page when it is gone.
  void onPromptShown();
  void onPromptGone();

  static constexpr int kPageCount = 13;

private:
  // A node drawn over `host` (selection ring, hit area), outset by `outset` on every side.
  struct Overlay {
    Node* node = nullptr;
    Node* host = nullptr;
    float outset = 0.0F;
  };
  // Mode illustration parts, placed from the art box size in doLayout.
  struct ModeArt {
    Flex* box = nullptr;
    Image* wallpaper = nullptr;
    std::vector<Flex*> parts;
    int mode = 0;
  };

  enum class PhoneState : std::uint8_t { NotRunning, Waiting, Paired, Failed };
  enum class SearchState : std::uint8_t { NotRunning, NoProgress };
  enum class UpdateState : std::uint8_t { Idle, Checking, UpToDate, Available, Failed };
  // Hidden: no Andromeda greeter installed, or greetd is already the display manager.
  enum class LoginState : std::uint8_t { Hidden, Offer, Switching, On, Failed };
  enum class Method : std::uint8_t { None, Face, Finger };

  // One unlock method row: hardware found, prints enrolled, last error.
  struct UnlockMethod {
    bool present = false;
    int enrolled = 0;
    bool failed = false;
    Flex* row = nullptr;
    Label* sub = nullptr;
    Button* setUp = nullptr;
    Flex* on = nullptr;
  };

  void doLayout(Renderer& renderer, float width, float height) override;
  void doUpdate(Renderer& renderer) override;
  std::unique_ptr<Flex> buildCard(float scale);
  void pickLanguage(std::string_view code);
  std::unique_ptr<Flex> buildWelcome(float scale);
  std::unique_ptr<Flex> buildBring(float scale);
  std::unique_ptr<Flex> buildAppearance(float scale);
  std::unique_ptr<Flex> buildLayout(float scale);
  void applyLayout(const std::string& preset);
  std::unique_ptr<Flex> buildKeyboard(float scale);
  std::unique_ptr<Flex> buildTimezone(float scale);
  std::unique_ptr<Flex> buildApps(float scale);
  std::unique_ptr<Flex> buildPhone(float scale);
  std::unique_ptr<Flex> buildUnlock(float scale);
  std::unique_ptr<Flex> buildLogin(float scale);
  std::unique_ptr<Flex> buildSearch(float scale);
  std::unique_ptr<Flex> buildUpdate(float scale);
  std::unique_ptr<Flex> buildDone(float scale);
  std::unique_ptr<Flex> makePage(int page, float scale, std::string_view titleKey, std::string_view bodyKey);
  // What follows a page's first `fixed` children scrolls when the sheet is short; they and the footer stay in view.
  std::unique_ptr<Flex>
  scrollBelow(int page, std::unique_ptr<Flex> column, std::size_t fixed, FlexAlign align, float scale);
  // A picture above a title; it gives its room up when the page does not fit.
  std::unique_ptr<Flex> makeCrest(int page, float scale, std::unique_ptr<Node> picture, float gap);
  std::unique_ptr<Flex> makeAlertRow(float scale, Label** textOut, std::function<void()> onRetry);
  std::unique_ptr<Flex> makeMethodRow(float scale, Method method);
  std::unique_ptr<Flex> makeThumb(float scale, std::string_view label, std::function<void()> onClick, Flex** frameOut,
                                  Flex** ringOut, Label** labelOut);
  void addOverlay(Node* node, Node* host, float outset);
  void layoutModeArt(const ModeArt& art);
  [[nodiscard]] bool pageShown(int page) const;
  void setStep(int step);
  void advance(int direction);
  void syncSelection();
  void syncPages();
  void refreshUi();
  void chooseWallpaper();
  void commit();
  void apply(first_start::Event event);

  void enterPage(int page);
  void leavePage(int page);
  void syncPhone();
  void renderQr(Renderer& renderer);
  void startPairing();
  void probeUnlock();
  void startEnrol(Method method);
  void stopEnrol();
  void finishEnrol(bool ok);
  void probeKeyboard();
  void syncKeyboard();
  void syncTimezone();
  void probeLogin();
  void switchLogin();
  void probeSearch();
  void checkUpdates();

  ConfigService* m_config = nullptr;
  LinkService* m_link = nullptr;
  SystemBus* m_systemBus = nullptr;
  std::function<SoftwareUpdateService*()> m_updates;
  // Unix time the wizard's check started; an older result is ignored.
  std::int64_t m_updateCheckStart = 0;
  std::string m_user;
  Flex* m_root = nullptr;
  // The scene root: the pages, and over them the import sheet.
  Node* m_frame = nullptr;
  std::unique_ptr<SetupWizardImport> m_import;
  setup::Folder* m_setupFolder = nullptr;
  setup::Steps* m_setupSteps = nullptr;
  // The last page's place for the steps card.
  Flex* m_stepsBox = nullptr;
  void syncSteps();
  Image* m_logo = nullptr;
  int m_step = 0;
  first_start::State m_firstStart = first_start::State::Done;
  bool m_preview = false;
  std::array<Flex*, kPageCount> m_pages{};
  std::array<ScrollView*, kPageCount> m_scrolls{};
  std::array<Flex*, kPageCount> m_crests{};
  std::array<Flex*, kPageCount> m_dots{};
  Flex* m_footer = nullptr;
  Button* m_leadButton = nullptr;
  Button* m_laterButton = nullptr;
  Button* m_primaryButton = nullptr;

  std::vector<Overlay> m_overlays;
  std::vector<ModeArt> m_modeArts;
  std::array<Flex*, 3> m_modeRings{};
  std::array<Label*, 3> m_modeLabels{};
  int m_mode = 0;

  std::array<Flex*, 4> m_layoutRings{};
  std::array<Label*, 4> m_layoutLabels{};
  std::string m_layoutPick;


  std::array<Flex*, 2> m_wallpaperRings{};
  std::array<Label*, 2> m_wallpaperLabels{};
  Image* m_bundledImage = nullptr;
  Image* m_pickedImage = nullptr;
  Node* m_addGlyph = nullptr;
  std::string m_pickedPath;
  bool m_pickedLoaded = false;
  int m_wallpaper = 0;
  std::string m_wallpaperDir;

  PhoneState m_phoneState = PhoneState::NotRunning;
  std::string m_phoneCode;
  std::string m_phoneDetail;
  bool m_pairingRequested = false;
  std::chrono::steady_clock::time_point m_pairingRequestedAt;
  Timer m_phoneTimer;
  Flex* m_phoneCard = nullptr;
  Flex* m_phoneAlert = nullptr;
  Label* m_phoneAlertText = nullptr;
  Node* m_qrGlyph = nullptr;
  Flex* m_qrBox = nullptr;
  Image* m_qrImage = nullptr;
  std::string m_phoneUri;
  std::string m_qrUri;
  Node* m_pairedGlyph = nullptr;
  Label* m_phoneHeadline = nullptr;
  Label* m_phoneBody = nullptr;
  Label* m_phoneCodeLabel = nullptr;
  Flex* m_phoneStatus = nullptr;

  UnlockMethod m_face;
  UnlockMethod m_finger;
  Method m_enrolling = Method::None;
  float m_enrolProgress = 0.0F;
  std::string m_enrolPrompt;
  std::unique_ptr<BiometricEnrollment> m_enroll;
  Flex* m_methodCard = nullptr;
  Node* m_unlockSeparator = nullptr;
  Flex* m_enrolCard = nullptr;
  Node* m_enrolFaceGlyph = nullptr;
  Node* m_enrolFingerGlyph = nullptr;
  CountdownRingNode* m_enrolRing = nullptr;
  Label* m_enrolHeadline = nullptr;
  Label* m_enrolPromptLabel = nullptr;

  SearchState m_searchState = SearchState::NotRunning;
  Flex* m_searchAlert = nullptr;
  Flex* m_searchInfo = nullptr;

  UpdateState m_updateState = UpdateState::Idle;
  std::string m_updateTitle;
  std::string m_updateSub;
  bool m_updateChecker = false;
  Flex* m_updateChecking = nullptr;
  Flex* m_updateResult = nullptr;
  Glyph* m_updateGlyph = nullptr;
  Label* m_updateTitleLabel = nullptr;
  Label* m_updateSubLabel = nullptr;
  Button* m_updateRetry = nullptr;
  LoginState m_loginState = LoginState::Hidden;
  bool m_linkInstalled = true;
  ShellWaylandConnection* m_wayland = nullptr;
  // Compositor settings (input.keyboard.layout), bound while the wizard is built.
  std::unique_ptr<SettingsControl> m_compositorSettings;
  // xkb layout names in catalog order, and their descriptions for the Select.
  std::vector<std::string> m_layoutNames;
  std::string m_layout;
  // The system keymap (localed X11Layout), which the compositor uses while input.keyboard.layout is unset.
  std::string m_systemLayout;
  Select* m_layoutSelect = nullptr;
  std::unique_ptr<TimeDateService> m_timedate;
  Select* m_zoneSelect = nullptr;
  Toggle* m_ntpToggle = nullptr;
  Label* m_zoneTimeLabel = nullptr;
  Label* m_zoneError = nullptr;
  std::size_t m_zoneCount = 0;
  // Default-app rows that have a choice (two or more candidates).
  int m_appRows = 0;
  // Display manager the user has now ("GDM"), empty without one; the reason when the switch failed.
  std::string m_loginCurrent;
  std::string m_loginError;
  Label* m_loginSubLabel = nullptr;
  Button* m_loginSwitch = nullptr;
  Glyph* m_loginOn = nullptr;
  // The login switch's reply can arrive after the panel is gone.
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
};
