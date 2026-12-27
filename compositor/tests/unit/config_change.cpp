#include "check.h"
#include "config/change.h"
#include "config/config.h"
#include "config/resolve.h"

using andromeda::AccelProfile;
using andromeda::Config;
using andromeda::FollowsMouse;
using andromeda::ConfigChange;
using andromeda::ConfigEffects;
using andromeda::ContentType;
using andromeda::InputSettings;
using andromeda::Keybind;
using andromeda::LayerRule;
using andromeda::AutoRotate;
using andromeda::LidClose;
using andromeda::ModifierKey;
using andromeda::OutputRule;
using andromeda::RegexPatterns;
using andromeda::SecurityContextRule;
using andromeda::WindowRule;
using andromeda::WorkspaceConfig;

ANDROMEDA_TEST(anIdenticalConfigChangesNothing) {
  const Config before;
  const Config after;
  const ConfigChange change = ConfigChange::between(before, after);
  // The whole point of the item: a reload that parsed the same file again must
  // report nothing to do, so nothing is re-applied and nothing flickers.
  CHECK(!change.any());
}

ANDROMEDA_TEST(aFirstLoadReportsEverything) {
  const ConfigChange change = ConfigChange::everything();
  CHECK(change.any());
  CHECK(change.appearance);
  CHECK(change.animation);
  CHECK(change.colors);
  CHECK(change.drm);
  CHECK(change.events);
  CHECK(change.input);
  CHECK(change.outputs);
  CHECK(change.scratchpads);
}

ANDROMEDA_TEST(eachSectionIsReportedOnItsOwn) {
  const Config before;

  {
    Config after;
    after.drm.ignoredPciAddresses.emplace_back("0000:01:00.0");
    const ConfigChange change = ConfigChange::between(before, after);
    CHECK(change.drm);
    CHECK(!ConfigEffects::between(before, after).any());
    CHECK_EQ(change.summary(), std::string("drm"));
  }

  {
    Config after;
    after.colors.accentPrimary[0] += 0.1F;
    const ConfigChange change = ConfigChange::between(before, after);
    CHECK(change.colors);
    CHECK(!change.appearance);
    CHECK_EQ(change.summary(), std::string("colors"));
  }
  {
    Config after;
    after.appearance.borderWidth += 1;
    const ConfigChange change = ConfigChange::between(before, after);
    CHECK(change.appearance);
    // A border width change must not reprogram keyboards or reconfigure outputs.
    CHECK(!change.input);
    CHECK(!change.outputs);
    CHECK(!change.keybinds);
  }
  {
    Config after;
    after.input.keyboard.repeatRate += 1;
    const ConfigChange change = ConfigChange::between(before, after);
    CHECK(change.input);
    CHECK(!change.appearance);
  }
  {
    Config after;
    after.input.mouse.accelProfile = AccelProfile{};
    const ConfigChange change = ConfigChange::between(before, after);
    CHECK(change.input);
    CHECK(!change.appearance);
  }
  {
    Config after;
    after.input.touchpad.enabled = false;
    CHECK(ConfigChange::between(before, after).input);
    CHECK(ConfigEffects::between(before, after).input);
  }
  {
    Config withRule;
    InputSettings::Device rule;
    rule.name = "Acme Precision Touchpad";
    withRule.input.devices.push_back(rule);
    Config after = withRule;
    after.input.devices.front().enabled = false;
    CHECK(ConfigChange::between(withRule, after).input);
    CHECK(ConfigEffects::between(withRule, after).input);
  }
  {
    Config after;
    after.input.touchpad.accelProfile.emplace();
    after.input.touchpad.accelProfile->kind = AccelProfile::Kind::Flat;
    const ConfigChange change = ConfigChange::between(before, after);
    CHECK(change.input);
    CHECK(ConfigEffects::between(before, after).input);
  }
  {
    Config after;
    after.input.touchpad.sensitivity = 0.5;
    CHECK(ConfigChange::between(before, after).input);
  }
  {
    Config after;
    after.input.touchpad.scrollFactor = InputSettings::Touchpad::ScrollFactor{.horizontal = 1.5, .vertical = 1.5};
    CHECK(ConfigChange::between(before, after).input);
    CHECK(ConfigEffects::between(before, after).input);
  }
  {
    Config after;
    after.input.touchpad.disableWhileTyping = false;
    CHECK(ConfigChange::between(before, after).input);
    CHECK(ConfigEffects::between(before, after).input);
  }
  {
    Config after;
    after.input.touchpad.disableOnExternalMouse = true;
    CHECK(ConfigChange::between(before, after).input);
    CHECK(ConfigEffects::between(before, after).input);
  }
  {
    Config after;
    after.input.middleClickPaste = !after.input.middleClickPaste;
    const ConfigChange change = ConfigChange::between(before, after);
    CHECK(change.input);
    CHECK(!change.general);
    CHECK(ConfigEffects::between(before, after).input);
  }
  {
    Config after;
    after.layout.gap += 1;
    const ConfigChange change = ConfigChange::between(before, after);
    CHECK(change.layout);
    CHECK(!change.appearance);
  }
  {
    Config after;
    after.general.xwayland = !after.general.xwayland;
    const ConfigChange change = ConfigChange::between(before, after);
    CHECK(change.general);
    CHECK(!change.input);
  }
  {
    Config after;
    after.events.lidClose = "systemctl suspend";
    const ConfigChange change = ConfigChange::between(before, after);
    CHECK(change.events);
    CHECK(!change.general);
    CHECK(!change.input);
    CHECK_EQ(change.summary(), std::string("events"));
  }
  {
    Config after;
    after.overview.zoom += 0.1;
    const ConfigChange change = ConfigChange::between(before, after);
    CHECK(change.overview);
    CHECK(!change.layout);
  }
  {
    Config after;
    after.workspaces.backAndForth = !after.workspaces.backAndForth;
    const ConfigChange change = ConfigChange::between(before, after);
    CHECK(change.workspaces);
    CHECK(!change.workspaceRules);
    CHECK(!ConfigEffects::between(before, after).workspaceInventory);
  }
  {
    Config after;
    after.workspaces.emptyAbove = !after.workspaces.emptyAbove;
    const ConfigChange change = ConfigChange::between(before, after);
    CHECK(change.workspaces);
    const ConfigEffects effects = ConfigEffects::between(before, after);
    CHECK(effects.workspaceInventory);
    CHECK(effects.workspaceLayout);
  }
  {
    Config after;
    after.animation.windowsMove.durationMs += 1;
    const ConfigChange change = ConfigChange::between(before, after);
    CHECK(change.animation);
    CHECK(!change.appearance);
    CHECK_EQ(change.summary(), std::string("animation"));
    const ConfigEffects effects = ConfigEffects::between(before, after);
    CHECK(effects.animation);
    CHECK(!effects.viewChrome);
  }
  {
    Config after;
    after.animation.dimUnfocused.dim = 0.25;
    const ConfigEffects effects = ConfigEffects::between(before, after);
    CHECK(effects.animation);
    CHECK(effects.viewChrome);
  }
}

ANDROMEDA_TEST(nestedAppearanceChangesAreCaught) {
  const Config before;
  Config after;
  // Nested structs need their own comparison, so a change buried a level down is
  // exactly what a defaulted operator== would miss if one were forgotten.
  after.appearance.blur.radius += 1;
  CHECK(ConfigChange::between(before, after).appearance);

  Config shadowed;
  shadowed.appearance.shadow.offsetX += 1;
  CHECK(ConfigChange::between(before, shadowed).appearance);

  Config scrolled;
  scrolled.layout.scrolling.defaultExtentFraction = 0.6;
  CHECK(ConfigChange::between(before, scrolled).layout);

  Config focused;
  focused.input.focus.followsMouse = FollowsMouse::Sloppy;
  CHECK(ConfigChange::between(before, focused).input);
}

ANDROMEDA_TEST(borderColorChangesAreColorChangesThatRefreshChrome) {
  const Config before;
  Config after;
  after.colors.border.focused[0] += 0.1F;
  const ConfigChange change = ConfigChange::between(before, after);
  CHECK(change.colors);
  CHECK(!change.appearance);

  const ConfigEffects effects = ConfigEffects::between(before, after);
  CHECK(effects.viewChrome);
  CHECK(effects.overview == ConfigEffects::Overview::Look);
  CHECK(!effects.invalidatesOverview());
  CHECK(!effects.workspaceLayout);
  CHECK(!effects.sceneBlur);
}

ANDROMEDA_TEST(themeLooksKeepTheOverviewAndLayoutFieldsCloseIt) {
  const Config before;
  Config theme;
  theme.appearance.scheme = andromeda::ColorScheme::Light;
  theme.appearance.accent = std::array<float, 4>{0.95F, 0.78F, 0.47F, 1.0F};
  theme.appearance.glassTint = 0.6;
  theme.appearance.windowGlassBlur = 0.8;
  theme.appearance.cornerRadius += 4;
  theme.appearance.blur.saturation += 0.2;
  theme.appearance.shadow.softness += 8;
  theme.colors.overview.backgroundTint[3] += 0.1F;
  const ConfigEffects themeEffects = ConfigEffects::between(before, theme);
  CHECK(themeEffects.overview == ConfigEffects::Overview::Look);
  CHECK(!themeEffects.invalidatesOverview());

  // One layout field beside the looks: the open overview laid out with the old ui scale.
  Config scaled = theme;
  scaled.appearance.uiScale = 1.25;
  CHECK(ConfigEffects::between(before, scaled).invalidatesOverview());
  // The title and tab bars above the tiles change their height with it.
  CHECK(!themeEffects.workspaceLayout);
  CHECK(ConfigEffects::between(before, scaled).workspaceLayout);
  Config unblurred = theme;
  unblurred.appearance.blur.enabled = false;
  CHECK(ConfigEffects::between(before, unblurred).invalidatesOverview());
}

ANDROMEDA_TEST(listSectionsAreCompared) {
  const Config before;

  {
    Config after;
    after.keybinds.push_back(Keybind{});
    const ConfigChange change = ConfigChange::between(before, after);
    CHECK(change.keybinds);
    CHECK(!change.appearance);
  }
  {
    Config after;
    after.outputs.push_back(OutputRule{});
    CHECK(ConfigChange::between(before, after).outputs);
  }
  {
    Config after;
    after.windowRules.push_back(WindowRule{});
    CHECK(ConfigChange::between(before, after).windowRules);
  }
  {
    Config after;
    after.layerRules.push_back(LayerRule{});
    CHECK(ConfigChange::between(before, after).layerRules);
  }
  {
    Config after;
    after.securityContextRules.push_back(SecurityContextRule{});
    CHECK(ConfigChange::between(before, after).securityContextRules);
  }
  {
    Config after;
    after.scratchpads.push_back({.name = "term", .spawnWhenEmpty = {}});
    const ConfigChange change = ConfigChange::between(before, after);
    CHECK(change.scratchpads);
    CHECK_EQ(change.summary(), std::string("scratchpads"));
  }
}

ANDROMEDA_TEST(ruleEqualityIgnoresTheCompiledRegex) {
  // Two rules built from the same patterns are the same rule, even though their
  // std::regex members are distinct objects that cannot be compared at all.
  Config before;
  Config after;
  WindowRule first;
  first.appIdPatterns.add("kitty");
  first.xdgTagPatterns.add("^main-window$");
  WindowRule second;
  second.appIdPatterns.add("kitty");
  second.xdgTagPatterns.add("^main-window$");
  before.windowRules.push_back(std::move(first));
  after.windowRules.push_back(std::move(second));

  CHECK(!ConfigChange::between(before, after).windowRules);
}

ANDROMEDA_TEST(ruleEqualityStillSeesAnXdgTagChange) {
  Config before;
  Config after;
  WindowRule first;
  first.appIdPatterns.add("game");
  first.xdgTagPatterns.add("^game-launcher$");
  WindowRule second;
  second.appIdPatterns.add("game");
  second.xdgTagPatterns.add("^game-running$");
  before.windowRules.push_back(std::move(first));
  after.windowRules.push_back(std::move(second));

  CHECK(ConfigChange::between(before, after).windowRules);
}

ANDROMEDA_TEST(ruleEqualityStillSeesAContentTypeChange) {
  Config before;
  Config after;
  WindowRule first;
  first.appIdPatterns.add("kitty");
  first.matchContentType = ContentType::Game;
  WindowRule second;
  second.appIdPatterns.add("kitty");
  second.matchContentType = ContentType::Video;
  before.windowRules.push_back(std::move(first));
  after.windowRules.push_back(std::move(second));

  CHECK(ConfigChange::between(before, after).windowRules);
}

ANDROMEDA_TEST(ruleEqualitySeesAnOptionChangeUnderTheSamePattern) {
  Config before;
  Config after;
  WindowRule first;
  first.appIdPatterns.add("kitty");
  WindowRule second;
  second.appIdPatterns.add("kitty");
  second.opacity = 0.9;
  before.windowRules.push_back(std::move(first));
  after.windowRules.push_back(std::move(second));

  CHECK(ConfigChange::between(before, after).windowRules);
}

ANDROMEDA_TEST(ruleEqualitySeesDefaultScratchpadChange) {
  Config before;
  Config after;
  WindowRule first;
  first.defaultScratchpad = "terminal";
  WindowRule second;
  second.defaultScratchpad = "music";
  before.windowRules.push_back(std::move(first));
  after.windowRules.push_back(std::move(second));

  CHECK(ConfigChange::between(before, after).windowRules);
}

ANDROMEDA_TEST(identicalConfigsProduceNoRuntimeEffects) {
  const Config before;
  const Config after;
  CHECK(!ConfigEffects::between(before, after).any());
}

ANDROMEDA_TEST(firstLoadInvalidatesEveryRuntimeConsumer) {
  const ConfigEffects effects = ConfigEffects::everything();
  CHECK(effects.outputState);
  CHECK(effects.tearingPolicy);
  CHECK(effects.directScanoutPolicy);
  CHECK(effects.workspaceInventory);
  CHECK(effects.workspaceLayout);
  CHECK(effects.sceneBlur);
  CHECK(effects.viewChrome);
  CHECK(effects.layerEffects);
  CHECK(effects.animation);
  CHECK(effects.input);
  CHECK(effects.overview == ConfigEffects::Overview::Close);
  CHECK(effects.dialogAttachment);
}

ANDROMEDA_TEST(dialogAttachmentFollowsTheSwitchAndWindowRules) {
  const Config before;
  Config disabled;
  disabled.general.attachModalDialogs = false;
  const ConfigEffects switched = ConfigEffects::between(before, disabled);
  CHECK(switched.dialogAttachment);
  CHECK(!switched.viewChrome);

  Config ruled;
  WindowRule optOut;
  optOut.matchDialog = true;
  optOut.attachToParent = false;
  ruled.windowRules.push_back(std::move(optOut));
  CHECK(ConfigEffects::between(before, ruled).dialogAttachment);

  // A rule that cannot decide attachment leaves dialogs alone.
  Config translucent;
  WindowRule faded;
  faded.opacity = 0.5;
  translucent.windowRules.push_back(std::move(faded));
  CHECK(!ConfigEffects::between(before, translucent).dialogAttachment);

  Config slower;
  slower.animation.overview.durationMs = 400;
  CHECK(!ConfigEffects::between(before, slower).dialogAttachment);
}

ANDROMEDA_TEST(anyColorChangeRefreshesEveryColorConsumer) {
  const Config before;
  Config after;
  after.colors.textPrimary[0] -= 0.1F;

  const ConfigEffects effects = ConfigEffects::between(before, after);
  CHECK_EQ(effects.summary(), std::string("view chrome, overview look"));
  CHECK(!effects.outputState);
  CHECK(!effects.workspaceLayout);
  CHECK(!effects.sceneBlur);
  CHECK(!effects.input);
}

ANDROMEDA_TEST(borderWidthRefreshesChromeAndWorkspaceLayout) {
  const Config before;
  Config after;
  after.appearance.borderWidth += 1;

  const ConfigEffects effects = ConfigEffects::between(before, after);
  CHECK(effects.workspaceLayout);
  CHECK(effects.viewChrome);
  CHECK(!effects.outputState);
  CHECK(!effects.workspaceInventory);
  CHECK(!effects.sceneBlur);
  CHECK(!effects.layerEffects);
  CHECK(!effects.input);
}

// Reapplying output state would drop the session's enable choices for every display.
ANDROMEDA_TEST(lidCloseOnlyReconcilesTheLidHold) {
  Config before;
  OutputRule panel;
  panel.name = "eDP-1";
  before.outputs.push_back(panel);
  Config after = before;
  after.outputs.front().lidClose = LidClose::Disable;

  const ConfigEffects effects = ConfigEffects::between(before, after);
  CHECK(effects.lidHold);
  CHECK(!effects.outputState);
}

// A profile only redraws: applying output state would modeset the display.
ANDROMEDA_TEST(colorProfileOnlyLoadsTheProfile) {
  Config before;
  OutputRule panel;
  panel.name = "eDP-1";
  before.outputs.push_back(panel);
  Config after = before;
  after.outputs.front().colorProfile = "/usr/share/color/icc/panel.icc";

  const ConfigEffects effects = ConfigEffects::between(before, after);
  CHECK(effects.colorProfile);
  CHECK(!effects.outputState);
  CHECK(ConfigEffects::between(after, before).colorProfile);
  CHECK(!ConfigEffects::between(after, after).colorProfile);
}

ANDROMEDA_TEST(autoRotateAndItsLockOnlyReconcileTheTurn) {
  Config before;
  OutputRule panel;
  panel.name = "eDP-1";
  before.outputs.push_back(panel);
  Config after = before;
  after.outputs.front().autoRotate = AutoRotate::Always;
  CHECK(ConfigEffects::between(before, after).autoRotate);
  CHECK(!ConfigEffects::between(before, after).outputState);

  after = before;
  after.outputs.front().rotationLock = 1;
  CHECK(ConfigEffects::between(before, after).autoRotate);
  CHECK(!ConfigEffects::between(before, after).outputState);
  CHECK(!ConfigEffects::between(before, before).autoRotate);
}

ANDROMEDA_TEST(layoutGapDoesNotReapplyOutputState) {
  const Config before;
  Config after;
  after.layout.gap += 1;

  const ConfigEffects effects = ConfigEffects::between(before, after);
  CHECK(effects.workspaceLayout);
  CHECK(!effects.outputState);
  CHECK(!effects.workspaceInventory);
  CHECK(!effects.viewChrome);
}

ANDROMEDA_TEST(layoutStrutsOnlyRefreshWorkspaceLayout) {
  const Config before;
  Config after;
  after.layout.struts.left = 32;
  after.layout.struts.bottom = -8;

  const ConfigEffects effects = ConfigEffects::between(before, after);
  CHECK(effects.workspaceLayout);
  CHECK(!effects.outputState);
  CHECK(!effects.workspaceInventory);
  CHECK(!effects.viewChrome);
  CHECK(!effects.layerEffects);
}

ANDROMEDA_TEST(workspaceRuleStrutsOnlyRefreshWorkspaceLayout) {
  Config before;
  andromeda::WorkspaceConfig rule;
  rule.name = "dev";
  before.workspaceRules.push_back(rule);
  Config after = before;
  after.workspaceRules[0].layout.struts.left = 24;

  const ConfigEffects effects = ConfigEffects::between(before, after);
  CHECK(effects.workspaceLayout);
  CHECK(!effects.outputState);
  CHECK(!effects.workspaceInventory);
  CHECK(!effects.viewChrome);
  CHECK(!effects.layerEffects);
}

ANDROMEDA_TEST(namedWorkspaceDeclarationChangesRefreshDynamicInventory) {
  const Config empty;
  Config configured;
  WorkspaceConfig named;
  named.name = "dev";
  configured.workspaceRules.push_back(std::move(named));

  const ConfigEffects added = ConfigEffects::between(empty, configured);
  CHECK(added.workspaceInventory);
  CHECK(added.workspaceLayout);
  CHECK(!added.outputState);

  const ConfigEffects removed = ConfigEffects::between(configured, empty);
  CHECK(removed.workspaceInventory);
  CHECK(removed.workspaceLayout);
  CHECK(!removed.outputState);

  Config renamed = configured;
  renamed.workspaceRules[0].name = "web";
  const ConfigEffects renameEffects = ConfigEffects::between(configured, renamed);
  CHECK(renameEffects.workspaceInventory);
  CHECK(renameEffects.workspaceLayout);
  CHECK(!renameEffects.outputState);

  Config retargeted = configured;
  retargeted.workspaceRules[0].output = "DP-1";
  const ConfigEffects retargetEffects = ConfigEffects::between(configured, retargeted);
  CHECK(retargetEffects.workspaceInventory);
  CHECK(retargetEffects.workspaceLayout);
  CHECK(!retargetEffects.outputState);
}

ANDROMEDA_TEST(workspaceRuleLayoutAndIndexEditsDoNotRefreshDynamicInventory) {
  Config named;
  WorkspaceConfig namedRule;
  namedRule.name = "dev";
  namedRule.output = "DP-1";
  namedRule.layout.mode = andromeda::LayoutMode::Scrolling;
  named.workspaceRules.push_back(std::move(namedRule));

  Config layoutChanged = named;
  layoutChanged.workspaceRules[0].layout.mode = andromeda::LayoutMode::Master;
  const ConfigEffects layoutEffects = ConfigEffects::between(named, layoutChanged);
  CHECK(layoutEffects.workspaceLayout);
  CHECK(!layoutEffects.workspaceInventory);
  CHECK(!layoutEffects.outputState);
  CHECK_EQ(layoutEffects.summary(), std::string{"workspace layout"});

  Config indexAdded = named;
  WorkspaceConfig indexRule;
  indexRule.index = 2;
  indexRule.output = "DP-1";
  indexRule.layout.mode = andromeda::LayoutMode::Dwindle;
  indexAdded.workspaceRules.push_back(std::move(indexRule));
  const ConfigEffects indexAddedEffects = ConfigEffects::between(named, indexAdded);
  CHECK(indexAddedEffects.workspaceLayout);
  CHECK(!indexAddedEffects.workspaceInventory);
  CHECK(!indexAddedEffects.outputState);
  CHECK_EQ(indexAddedEffects.summary(), std::string{"workspace layout"});

  Config indexRetargeted = indexAdded;
  indexRetargeted.workspaceRules[1].index = 3;
  indexRetargeted.workspaceRules[1].output = "DP-2";
  const ConfigEffects indexRetargetedEffects = ConfigEffects::between(indexAdded, indexRetargeted);
  CHECK(indexRetargetedEffects.workspaceLayout);
  CHECK(!indexRetargetedEffects.workspaceInventory);
  CHECK(!indexRetargetedEffects.outputState);
  CHECK_EQ(indexRetargetedEffects.summary(), std::string{"workspace layout"});
}

ANDROMEDA_TEST(outputStateAndWorkspaceInventoryAreIndependent) {
  Config before;
  OutputRule original;
  original.name = "HEADLESS-1";
  before.outputs.push_back(original);

  Config stateChanged = before;
  stateChanged.outputs[0].scale = 2.0;
  const ConfigEffects stateEffects = ConfigEffects::between(before, stateChanged);
  CHECK(stateEffects.outputState);
  CHECK(!stateEffects.workspaceInventory);
  CHECK(!stateEffects.workspaceLayout);

  Config vrrChanged = before;
  vrrChanged.outputs[0].vrr = andromeda::VrrMode::Fullscreen;
  const ConfigEffects vrrEffects = ConfigEffects::between(before, vrrChanged);
  CHECK(vrrEffects.outputState);
  CHECK(!vrrEffects.workspaceInventory);

  Config hdrChanged = before;
  hdrChanged.outputs[0].hdr = andromeda::HdrMode::On;
  const ConfigEffects hdrEffects = ConfigEffects::between(before, hdrChanged);
  CHECK(hdrEffects.outputState);
  CHECK(!hdrEffects.workspaceInventory);

  Config sdrWhiteChanged = before;
  sdrWhiteChanged.outputs[0].sdrWhite = 300.0F;
  const ConfigEffects sdrWhiteEffects = ConfigEffects::between(before, sdrWhiteChanged);
  CHECK(sdrWhiteEffects.outputState);
  CHECK(!sdrWhiteEffects.workspaceInventory);

  Config bitDepthChanged = before;
  bitDepthChanged.outputs[0].bitDepth = 10;
  const ConfigEffects bitDepthEffects = ConfigEffects::between(before, bitDepthChanged);
  CHECK(bitDepthEffects.outputState);
  CHECK(!bitDepthEffects.workspaceInventory);

  Config inventoryChanged = before;
  inventoryChanged.outputs[0].workspaces = std::vector<std::string>{"1", "dev"};
  const ConfigEffects inventoryEffects = ConfigEffects::between(before, inventoryChanged);
  CHECK(!inventoryEffects.outputState);
  CHECK(inventoryEffects.workspaceInventory);
  CHECK(inventoryEffects.workspaceLayout);

  Config countedInventory = before;
  countedInventory.outputs[0].workspaces = size_t{2};
  Config namedInventory = countedInventory;
  namedInventory.outputs[0].workspaces = std::vector<std::string>{"1", "2"};
  const ConfigEffects inventoryKindEffects = ConfigEffects::between(countedInventory, namedInventory);
  CHECK(!inventoryKindEffects.outputState);
  CHECK(inventoryKindEffects.workspaceInventory);
  CHECK(inventoryKindEffects.workspaceLayout);

  Config minimumChanged = before;
  minimumChanged.outputs[0].minWorkspaces = 3;
  const ConfigEffects minimumEffects = ConfigEffects::between(before, minimumChanged);
  CHECK(!minimumEffects.outputState);
  CHECK(minimumEffects.workspaceInventory);
  CHECK(minimumEffects.workspaceLayout);

  Config disabled = before;
  disabled.outputs[0].enabled = false;
  const ConfigEffects disableEffects = ConfigEffects::between(before, disabled);
  CHECK(disableEffects.outputState);
  CHECK(!disableEffects.workspaceInventory);
  CHECK(!disableEffects.workspaceLayout);

  const ConfigEffects reenableEffects = ConfigEffects::between(disabled, before);
  CHECK(reenableEffects.outputState);
  CHECK(!reenableEffects.workspaceInventory);
}

ANDROMEDA_TEST(outputSdrTransferReloadOnlyRefreshesOutputState) {
  Config before;
  OutputRule original;
  original.name = "HEADLESS-1";
  before.outputs.push_back(original);

  Config after = before;
  after.outputs[0].sdrTransfer = andromeda::SdrTransfer::Srgb;
  CHECK(ConfigChange::between(before, after).outputs);
  const ConfigEffects changed = ConfigEffects::between(before, after);
  CHECK(changed.outputState);
  CHECK_EQ(changed.summary(), std::string{"output state"});

  const ConfigEffects reset = ConfigEffects::between(after, before);
  CHECK(reset.outputState);
  CHECK_EQ(reset.summary(), std::string{"output state"});
  CHECK(!ConfigEffects::between(after, after).any());
}

ANDROMEDA_TEST(outputScrollingDefaultOnlyRefreshesWorkspaceLayout) {
  Config before;
  OutputRule output;
  output.name = "HEADLESS-1";
  before.outputs.push_back(output);

  Config after = before;
  after.outputs[0].layout.scrolling.defaultExtentFraction = 0.75;

  const ConfigChange change = ConfigChange::between(before, after);
  CHECK(change.outputs);
  CHECK(!change.layout);

  const ConfigEffects effects = ConfigEffects::between(before, after);
  CHECK(effects.workspaceLayout);
  CHECK(!effects.outputState);
  CHECK(!effects.tearingPolicy);
  CHECK(!effects.directScanoutPolicy);
  CHECK(!effects.workspaceInventory);
  CHECK(!effects.sceneBlur);
  CHECK(!effects.viewChrome);
  CHECK(!effects.layerEffects);
  CHECK(!effects.animation);
  CHECK(!effects.input);
  CHECK(effects.overview == ConfigEffects::Overview::None);
  CHECK(effects.invalidatesOverview());
  CHECK_EQ(effects.summary(), std::string("workspace layout"));
}

ANDROMEDA_TEST(outputWorkspaceAxisOnlyRefreshesWorkspaceLayout) {
  Config before;
  OutputRule output;
  output.name = "HEADLESS-1";
  before.outputs.push_back(output);

  Config after = before;
  after.outputs[0].workspaceAxis = andromeda::WorkspaceAxis::Horizontal;

  const ConfigEffects effects = ConfigEffects::between(before, after);
  CHECK(effects.workspaceLayout);
  CHECK(effects.invalidatesOverview());
  CHECK(!effects.outputState);
  CHECK(!effects.workspaceInventory);
  CHECK_EQ(effects.summary(), std::string("workspace layout"));
}

ANDROMEDA_TEST(outputRuleNameSetChangesRefreshIdentityDependentEffects) {
  Config before;
  OutputRule connector;
  connector.name = "HDMI-A-1";
  before.outputs.push_back(connector);

  Config descriptorAdded = before;
  OutputRule descriptor;
  descriptor.name = "Microstep MSI G2712F CD6T084401192";
  descriptorAdded.outputs.push_back(descriptor);
  const ConfigEffects added = ConfigEffects::between(before, descriptorAdded);
  CHECK(added.outputState);
  CHECK(added.tearingPolicy);
  CHECK(added.directScanoutPolicy);
  CHECK(added.workspaceInventory);
  CHECK(added.workspaceLayout);

  Config caseOnly = before;
  caseOnly.outputs[0].name = "hdmi-a-1";
  const ConfigEffects caseEffects = ConfigEffects::between(before, caseOnly);
  CHECK(!caseEffects.outputState);
  CHECK(!caseEffects.tearingPolicy);
  CHECK(!caseEffects.directScanoutPolicy);
  CHECK(!caseEffects.workspaceInventory);
  CHECK(!caseEffects.workspaceLayout);
}

ANDROMEDA_TEST(descriptorRuleWithoutSelectorInvalidatesDisplacedScreenOverride) {
  Config before;
  before.effects.screen = "default-screen";
  OutputRule connector;
  connector.name = "HDMI-A-1";
  connector.screenEffect = "connector-screen";
  before.outputs.push_back(connector);
  const andromeda::OutputIdentity identity{
      .connector = "HDMI-A-1", .make = "Microstep", .model = "MSI G2712F", .serial = "CD6T084401192"
  };
  CHECK(andromeda::findOutputRule(before, identity)->screenEffect == "connector-screen");

  Config after = before;
  OutputRule descriptor;
  descriptor.name = "Microstep MSI G2712F CD6T084401192";
  after.outputs.push_back(descriptor);
  CHECK(!andromeda::findOutputRule(after, identity)->screenEffect.has_value());
  CHECK(ConfigEffects::between(before, after).effects);
  CHECK(ConfigEffects::between(after, before).effects);

  Config caseOnly = before;
  caseOnly.outputs.front().name = "hdmi-a-1";
  CHECK(!ConfigEffects::between(before, caseOnly).effects);
  before.outputs.front().screenEffect.reset();
  after.outputs.front().screenEffect.reset();
  CHECK(!ConfigEffects::between(before, after).effects);
}

ANDROMEDA_TEST(tearingPolicyDoesNotReapplyOutputStateOrInvalidateOverview) {
  Config before;
  OutputRule output;
  output.name = "HEADLESS-1";
  before.outputs.push_back(output);

  Config allowed = before;
  allowed.outputs[0].allowTearing = true;
  const ConfigEffects outputEffects = ConfigEffects::between(before, allowed);
  CHECK(outputEffects.tearingPolicy);
  CHECK(!outputEffects.outputState);
  CHECK(!outputEffects.workspaceInventory);
  CHECK(!outputEffects.workspaceLayout);
  CHECK(!outputEffects.invalidatesOverview());
  CHECK_EQ(outputEffects.summary(), std::string("tearing policy"));

  Config forcedByRule = before;
  WindowRule game;
  game.appIdPatterns.add("^game$");
  game.xdgTagPatterns.add("^game-running$");
  game.matchContentType = ContentType::Game;
  game.allowTearing = true;
  forcedByRule.windowRules.push_back(game);
  const ConfigEffects ruleEffects = ConfigEffects::between(before, forcedByRule);
  CHECK(ruleEffects.tearingPolicy);
  CHECK(ruleEffects.viewChrome);
  CHECK(!ruleEffects.outputState);
  CHECK_EQ(ruleEffects.summary(), std::string("tearing policy, view chrome, overview close"));

  Config vetoedByRule = before;
  game.allowTearing = false;
  vetoedByRule.windowRules.push_back(game);
  CHECK(ConfigEffects::between(before, vetoedByRule).tearingPolicy);

  Config changedContentMatcher = forcedByRule;
  changedContentMatcher.windowRules[0].matchContentType = ContentType::Video;
  CHECK(ConfigEffects::between(forcedByRule, changedContentMatcher).tearingPolicy);

  Config changedFloatingMatcher = forcedByRule;
  changedFloatingMatcher.windowRules[0].matchFloating = true;
  CHECK(ConfigEffects::between(forcedByRule, changedFloatingMatcher).tearingPolicy);

  Config changedEdgesMatcher = forcedByRule;
  changedEdgesMatcher.windowRules[0].matchMaximizedToEdges = true;
  CHECK(ConfigEffects::between(forcedByRule, changedEdgesMatcher).tearingPolicy);

  Config changedPinnedMatcher = forcedByRule;
  changedPinnedMatcher.windowRules[0].matchPinned = true;
  CHECK(ConfigEffects::between(forcedByRule, changedPinnedMatcher).tearingPolicy);

  Config changedScratchpadMatcher = forcedByRule;
  changedScratchpadMatcher.windowRules[0].matchScratchpad = true;
  CHECK(ConfigEffects::between(forcedByRule, changedScratchpadMatcher).tearingPolicy);

  Config changedAloneMatcher = forcedByRule;
  changedAloneMatcher.windowRules[0].matchAlone = true;
  CHECK(ConfigEffects::between(forcedByRule, changedAloneMatcher).tearingPolicy);

  Config changedLayoutMatcher = forcedByRule;
  changedLayoutMatcher.windowRules[0].matchLayouts = {andromeda::LayoutMode::Floating};
  CHECK(ConfigChange::between(forcedByRule, changedLayoutMatcher).windowRules);
  CHECK(ConfigEffects::between(forcedByRule, changedLayoutMatcher).tearingPolicy);

  Config changedOnlyWindowMatcher = forcedByRule;
  changedOnlyWindowMatcher.windowRules[0].matchOnlyWindow = true;
  CHECK(ConfigEffects::between(forcedByRule, changedOnlyWindowMatcher).tearingPolicy);

  Config changedCastTargetMatcher = forcedByRule;
  changedCastTargetMatcher.windowRules[0].matchCastTarget = true;
  CHECK(ConfigEffects::between(forcedByRule, changedCastTargetMatcher).tearingPolicy);

  Config changedTagMatcher = forcedByRule;
  changedTagMatcher.windowRules[0].xdgTagPatterns = RegexPatterns{}.add("^game-launcher$");
  CHECK(ConfigEffects::between(forcedByRule, changedTagMatcher).tearingPolicy);

  Config unrelatedRule = before;
  WindowRule translucent;
  translucent.appIdPatterns.add("^terminal$");
  translucent.matchContentType = ContentType::Photo;
  translucent.opacity = 0.9;
  unrelatedRule.windowRules.push_back(translucent);
  const ConfigEffects unrelatedEffects = ConfigEffects::between(before, unrelatedRule);
  CHECK(!unrelatedEffects.tearingPolicy);
  CHECK(unrelatedEffects.viewChrome);
}

ANDROMEDA_TEST(animationEventEffectsRaiseEffects) {
  const Config before;
  Config opening = before;
  opening.animation.windowsIn.effect = "fade";
  CHECK(ConfigEffects::between(before, opening).effects);
  Config overview = before;
  overview.animation.overview.effect = "zoom";
  CHECK(ConfigEffects::between(before, overview).effects);
  Config slower = before;
  slower.animation.overview.durationMs = 400;
  CHECK(!ConfigEffects::between(before, slower).effects);
}

ANDROMEDA_TEST(windowRulesRaiseEffectsOnlyWhenARuleSelectsAnEffect) {
  Config before;
  WindowRule translucent;
  translucent.appIdPatterns.add("^foot$");
  translucent.opacity = 0.9;
  before.windowRules.push_back(translucent);
  Config opacityOnly = before;
  opacityOnly.windowRules[0].opacity = 0.8;
  const ConfigEffects opacityEffects = ConfigEffects::between(before, opacityOnly);
  CHECK(opacityEffects.viewChrome);
  CHECK(!opacityEffects.effects);

  Config selecting;
  WindowRule lines;
  lines.appIdPatterns.add("^foot$");
  lines.windowEffect = "lines";
  selecting.windowRules.push_back(lines);
  Config rematched = selecting;
  rematched.windowRules[0].appIdPatterns = RegexPatterns{}.add("^kitty$");
  CHECK(ConfigEffects::between(selecting, rematched).effects);
}

ANDROMEDA_TEST(directScanoutPolicyForcesOnlyItsRuntimeEffect) {
  Config before;
  OutputRule output;
  output.name = "HEADLESS-1";
  before.outputs.push_back(output);

  Config disabled = before;
  disabled.outputs[0].directScanout = false;
  const ConfigEffects disableEffects = ConfigEffects::between(before, disabled);
  CHECK(disableEffects.directScanoutPolicy);
  CHECK(!disableEffects.outputState);
  CHECK(!disableEffects.tearingPolicy);
  CHECK(!disableEffects.workspaceInventory);
  CHECK(!disableEffects.workspaceLayout);
  CHECK(!disableEffects.invalidatesOverview());
  CHECK_EQ(disableEffects.summary(), std::string("direct scanout policy"));

  const ConfigEffects enableEffects = ConfigEffects::between(disabled, before);
  CHECK(enableEffects.directScanoutPolicy);
  CHECK(!enableEffects.outputState);

  Config additionalOutput = before;
  OutputRule second;
  second.name = "DP-1";
  additionalOutput.outputs.push_back(second);
  CHECK(ConfigEffects::between(before, additionalOutput).directScanoutPolicy);

  Config onlyDisabled;
  onlyDisabled.outputs.push_back(disabled.outputs[0]);
  CHECK(ConfigEffects::between(onlyDisabled, Config{}).directScanoutPolicy);

  Config onlyDefault;
  onlyDefault.outputs.push_back(before.outputs[0]);
  CHECK(ConfigEffects::between(onlyDefault, Config{}).directScanoutPolicy);
}

ANDROMEDA_TEST(vrrPolicyTracksFullscreenOnlyWhenRequested) {
  CHECK(!andromeda::vrrEnabled(andromeda::VrrMode::Disabled, false));
  CHECK(!andromeda::vrrEnabled(andromeda::VrrMode::Disabled, true));
  CHECK(andromeda::vrrEnabled(andromeda::VrrMode::Always, false));
  CHECK(andromeda::vrrEnabled(andromeda::VrrMode::Always, true));
  CHECK(!andromeda::vrrEnabled(andromeda::VrrMode::Fullscreen, false));
  CHECK(andromeda::vrrEnabled(andromeda::VrrMode::Fullscreen, true));
  CHECK(!andromeda::vrrEnabled(andromeda::VrrMode::FullscreenAny, false));
  CHECK(andromeda::vrrEnabled(andromeda::VrrMode::FullscreenAny, true));
  CHECK(!andromeda::vrrEnabled(andromeda::VrrMode::Games, false));
  CHECK(andromeda::vrrEnabled(andromeda::VrrMode::Games, true));
}

ANDROMEDA_TEST(hdrPolicyTracksEligibilityForEachMode) {
  CHECK(!andromeda::hdrEnabled(andromeda::HdrMode::Off, false, false));
  CHECK(andromeda::hdrEnabled(andromeda::HdrMode::On, false, false));
  CHECK(!andromeda::hdrEnabled(andromeda::HdrMode::Auto, true, false));
  CHECK(andromeda::hdrEnabled(andromeda::HdrMode::Auto, true, true));
  CHECK(!andromeda::hdrEnabled(andromeda::HdrMode::Fullscreen, false, false));
  CHECK(andromeda::hdrEnabled(andromeda::HdrMode::Fullscreen, true, false));
}

ANDROMEDA_TEST(blurRulesAndInputReachOnlyTheirConsumers) {
  const Config before;

  Config blurred;
  blurred.appearance.blur.radius += 1;
  const ConfigEffects blurEffects = ConfigEffects::between(before, blurred);
  CHECK(blurEffects.sceneBlur);
  CHECK(blurEffects.viewChrome);
  CHECK(blurEffects.layerEffects);
  CHECK(!blurEffects.workspaceLayout);

  Config windowed;
  windowed.windowRules.push_back(WindowRule{});
  const ConfigEffects windowEffects = ConfigEffects::between(before, windowed);
  CHECK(windowEffects.viewChrome);
  CHECK(!windowEffects.layerEffects);

  Config layered;
  layered.layerRules.push_back(LayerRule{});
  const ConfigEffects layerEffects = ConfigEffects::between(before, layered);
  CHECK(layerEffects.layerEffects);
  CHECK(!layerEffects.viewChrome);

  Config inputChanged;
  inputChanged.input.keyboard.repeatRate += 1;
  const ConfigEffects inputEffects = ConfigEffects::between(before, inputChanged);
  CHECK(inputEffects.input);
  CHECK(!inputEffects.outputState);
  CHECK(!inputEffects.workspaceLayout);
  CHECK(!inputEffects.viewChrome);

  Config cursorChanged;
  cursorChanged.input.cursor.hardwareCursor = false;
  CHECK(ConfigEffects::between(before, cursorChanged).input);
}

ANDROMEDA_TEST(ruleRequestingOptimizedBlurReachesTheOutputs) {
  Config before;
  before.appearance.blur.optimized = false;
  CHECK(!before.optimizedBlurNeeded());

  // Adding a window rule normally only touches view chrome, but a rule that
  // asks for the cached background blur has to create it on every output.
  Config windowed = before;
  WindowRule rule;
  rule.blurOptimized = true;
  windowed.windowRules.push_back(rule);
  CHECK(windowed.optimizedBlurNeeded());
  CHECK(ConfigEffects::between(before, windowed).sceneBlur);

  Config layered = before;
  LayerRule layerRule;
  layerRule.optimized = true;
  layered.layerRules.push_back(layerRule);
  CHECK(layered.optimizedBlurNeeded());
  CHECK(ConfigEffects::between(before, layered).sceneBlur);

  Config optedOut = before;
  WindowRule plain;
  plain.blurOptimized = false;
  optedOut.windowRules.push_back(plain);
  CHECK(!optedOut.optimizedBlurNeeded());
  CHECK(!ConfigEffects::between(before, optedOut).sceneBlur);
}

ANDROMEDA_TEST(overviewInvalidationExcludesIrrelevantRuntimeEffects) {
  const Config before;

  Config overviewChanged;
  overviewChanged.overview.zoom += 0.1;
  const ConfigEffects overviewEffects = ConfigEffects::between(before, overviewChanged);
  CHECK(overviewEffects.overview == ConfigEffects::Overview::Close);
  CHECK(overviewEffects.invalidatesOverview());
  CHECK_EQ(overviewEffects.summary(), std::string("overview close"));

  Config generalChanged;
  generalChanged.general.autostart.emplace_back("true");
  const ConfigEffects generalEffects = ConfigEffects::between(before, generalChanged);
  CHECK(!generalEffects.any());
  CHECK(!generalEffects.invalidatesOverview());

  Config inputChanged;
  inputChanged.input.keyboard.repeatDelay += 1;
  const ConfigEffects inputEffects = ConfigEffects::between(before, inputChanged);
  CHECK(inputEffects.any());
  CHECK(!inputEffects.invalidatesOverview());

  Config hotCornerChanged;
  hotCornerChanged.hotCorners.corners[0].enabled = true;
  const ConfigEffects hotCornerEffects = ConfigEffects::between(before, hotCornerChanged);
  CHECK(hotCornerEffects.input);
  CHECK(hotCornerEffects.overview == ConfigEffects::Overview::None);
  CHECK(!hotCornerEffects.invalidatesOverview());
  CHECK(ConfigChange::between(before, hotCornerChanged).hotCorners);

  Config gestureChanged;
  gestureChanged.gestures.threeVertical.use = andromeda::GestureUse::Overview;
  const ConfigEffects gestureEffects = ConfigEffects::between(before, gestureChanged);
  CHECK(gestureEffects.input);
  CHECK(!gestureEffects.invalidatesOverview());
  CHECK(ConfigChange::between(before, gestureChanged).gestures);
}

ANDROMEDA_TEST(aFailedReloadResultCarriesNoChangesOrEffects) {
  const andromeda::ConfigReloadResult result;
  CHECK(!result.success);
  CHECK(!result.change.any());
  CHECK(!result.effects.any());
}

ANDROMEDA_TEST(effectPoolDefinitionsAndMemberOrderRaiseEffectsChange) {
  Config before;
  before.effects.pools.push_back({.name = "borders", .kind = andromeda::EffectKind::Border, .members = {"z", "a"}});
  Config after = before;
  CHECK(!ConfigEffects::between(before, after).effects);
  after.effects.pools[0].selection = andromeda::EffectSelectionPolicy::RoundRobin;
  CHECK(ConfigEffects::between(before, after).effects);
  after = before;
  after.effects.pools[0].members = {"a", "z"};
  CHECK(ConfigEffects::between(before, after).effects);
  after = before;
  after.effects.pools.clear();
  CHECK(ConfigEffects::between(before, after).effects);
}

ANDROMEDA_TEST(effectActionRootChangesDrivePreparation) {
  Config before;
  Keybind selected;
  CHECK(andromeda::parseAction("effect-window-set:pool/window-1", selected));
  before.keybinds = {selected};
  Config after = before;
  CHECK(andromeda::parseAction("effect-window-cycle:pool/window-2", after.keybinds.front()));
  CHECK(!ConfigEffects::between(before, after).effects);
  after.keybinds.front().cooldownMs = 100;
  after.keybinds.front().submap = "effects";
  CHECK(!ConfigEffects::between(before, after).effects);
  after.hotCorners.corners[0].enabled = true;
  after.hotCorners.corners[0].action = selected;
  CHECK(!ConfigEffects::between(before, after).effects);
  after.keybinds.clear();
  CHECK(!ConfigEffects::between(before, after).effects);
  after.hotCorners.corners[0].enabled = false;
  CHECK(ConfigEffects::between(before, after).effects);
  CHECK(andromeda::configuredEffectActionRoots(after).empty());
  after = before;
  CHECK(andromeda::parseAction("effect-window-set:other", after.keybinds.front()));
  CHECK(ConfigEffects::between(before, after).effects);
  after = before;
  CHECK(andromeda::parseAction("effect-window-set:off", after.keybinds.front()));
  CHECK(ConfigEffects::between(before, after).effects);
  after = before;
  CHECK(andromeda::parseAction("effect-window-cycle", after.keybinds.front()));
  CHECK(ConfigEffects::between(before, after).effects);
}

ANDROMEDA_TEST(effectActionRootsAreUniqueAcrossKeybindsAndCorners) {
  Config config;
  config.keybinds.clear();
  for (const std::string action : {"effect-border-set:zebra", "effect-screen-cycle:alpha", "effect-border-set:zebra"}) {
    Keybind bind;
    CHECK(andromeda::parseAction(action, bind));
    config.keybinds.push_back(bind);
  }
  config.hotCorners.corners[0].enabled = true;
  config.hotCorners.corners[0].action = config.keybinds.front();
  CHECK(andromeda::configuredEffectActionRoots(config) == std::vector<std::string>({"alpha", "zebra"}));

  // A gesture's action counts only while the gesture runs actions.
  andromeda::Keybind swiped;
  CHECK(andromeda::parseAction("effect-window-set:swiped", swiped));
  config.gestures.fourPinch.actions[0] = swiped;
  CHECK(andromeda::configuredEffectActionRoots(config) == std::vector<std::string>({"alpha", "zebra"}));
  config.gestures.fourPinch.use = andromeda::GestureUse::Actions;
  CHECK(andromeda::configuredEffectActionRoots(config) == std::vector<std::string>({"alpha", "swiped", "zebra"}));
}

ANDROMEDA_TEST(titleBarGeometryReloadRearrangesWorkspaces) {
  Config before;
  Config after = before;
  after.appearance.titleBar.height = before.appearance.titleBar.height + 8;
  CHECK(ConfigEffects::between(before, after).workspaceLayout);
  CHECK(ConfigEffects::between(before, after).viewChrome);
  after = before;
  after.appearance.titleBar.mode = andromeda::TitleBarMode::Forced;
  CHECK(ConfigEffects::between(before, after).workspaceLayout);
  after = before;
  after.colors.titleBar.close[0] = 0.25F;
  CHECK(!ConfigEffects::between(before, after).workspaceLayout);
  CHECK(ConfigEffects::between(before, after).viewChrome);
}

int main() { return RUN_TESTS(); }
