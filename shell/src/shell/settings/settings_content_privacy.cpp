#include "shell/settings/settings_content_privacy.h"

#include "auth/biometric_enrollment.h"
#include "i18n/i18n.h"
#include "render/scene/accessible.h"
#include "shell/settings/settings_content_common.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_group.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_row_pieces.h"
#include "tokens/list.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/style.h"

#include <algorithm>
#include <filesystem>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <variant>

namespace settings {
  namespace {
    using namespace page_rows;

    constexpr float kFieldWidth = 240.0F;

    std::unique_ptr<Node> settingToggle(bool on, std::vector<std::string> path, const SettingsPrivacyContext& ctx) {
      return ui::toggle({
          .checked = on,
          .scale = ctx.scale,
          .onChange = [set = ctx.setBool, path = std::move(path)](bool checked) { set(path, checked); },
      });
    }

    // The pieces of what is set up, or that there is nothing yet.
    void addPieces(Flex& content, std::unique_ptr<Flex> grid, const SettingsPrivacyContext& ctx) {
      if (grid->children().empty()) {
        content.addChild(pieces::note(i18n::tr("settings.privacy.not-set-up"), ctx.scale));
      } else {
        content.addChild(std::move(grid));
      }
    }

    // Rulebook 9.10 destructive text action: danger_text label, fill_1 hover, fill_2 pressed.
    std::unique_ptr<Node> dangerTextButton(std::string text, float scale, std::function<void()> onClick) {
      const ColorSpec none = clearColorSpec();
      const ColorSpec label = colorSpecFromRole(ColorRole::DangerText);
      const Button::ButtonStateColors rest{.bg = none, .border = none, .label = label};
      const Button::ButtonStateColors hover{.bg = colorSpecFromRole(ColorRole::Fill1), .border = none, .label = label};
      const Button::ButtonStateColors pressed{
          .bg = colorSpecFromRole(ColorRole::Fill2), .border = none, .label = label
      };
      return ui::button({
          .text = std::move(text),
          .fontSize = Style::fontSizeBody * scale,
          .variant = ButtonVariant::Ghost,
          .customPalette =
              Button::ButtonPalette{
                  .borderWidth = 0.0F, .normal = rest, .hover = hover, .pressed = pressed, .disabled = rest
              },
          .minHeight = Tokens::sizeControlS * scale,
          .paddingV = 0.0F,
          .paddingH = Style::spaceSm * scale,
          .radius = Style::scaledRadiusMd(scale),
          .onClick = std::move(onClick),
      });
    }

    // Rows that repeat a button: its name says which of them it acts on.
    std::unique_ptr<Node> actsOn(std::unique_ptr<Node> button, const std::string& text, const std::string& what) {
      button->accessibleState().name = text + ", " + what;
      return button;
    }

    void addStatus(Flex& content, const SettingsPrivacyContext& ctx) {
      if (ctx.status.empty()) {
        return;
      }
      auto r = row(ctx.scale);
      r->addChild(ui::label({.text = ctx.status, .fontSize = Style::fontSizeCaption * ctx.scale,
                             .color = colorSpecFromRole(ColorRole::DangerText)}));
      content.addChild(std::move(r));
    }

    void addFacePage(Flex& content, const SettingsPrivacyContext& ctx) {
      const float scale = ctx.scale;
      if (!ctx.facePresent) {
        addEmptyState(content, "face-id-error", i18n::tr("settings.privacy.face-unavailable"), scale);
        return;
      }
      content.addChild(
          pieces::heading(
              i18n::tr("settings.privacy.faces"), scale,
              plainButton(i18n::tr("settings.privacy.add-face"), ButtonVariant::Default, scale, ctx.addFace)
          )
      );
      auto faces = pieces::pairs(scale);
      const std::string rename = i18n::tr("settings.privacy.rename");
      const std::string remove = i18n::tr("settings.privacy.remove");
      for (const auto& face : ctx.faces) {
        auto acts = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale});
        acts->addChild(actsOn(
            plainButton(
                rename, ButtonVariant::Default, scale,
                [open = ctx.openDetail, face] { open("privacy:" + face + "\trename"); }
            ),
            rename, face
        ));
        acts->addChild(actsOn(
            dangerTextButton(remove, scale, [removeFace = ctx.removeFace, face] { removeFace(face); }), remove, face
        ));
        faces->addChild(pieces::line("face-id", face, std::move(acts), scale));
      }
      addPieces(content, std::move(faces), ctx);
      addStatus(content, ctx);

      content.addChild(pieces::heading(i18n::tr("settings.privacy.face-use-for"), scale));
      auto uses = pieces::pairs(scale);
      uses->addChild(
          pieces::line(
              {}, i18n::tr("settings.privacy.use-unlock"), settingToggle(ctx.faceUnlock, {"lockscreen", "face"}, ctx),
              scale
          )
      );
      if (ctx.faceAdminKnown) {
        uses->addChild(
            pieces::line(
                {}, i18n::tr("settings.privacy.use-admin"),
                ui::toggle({.checked = ctx.faceAdmin, .scale = scale, .onChange = ctx.setFaceAdmin}), scale
            )
        );
      }
      uses->addChild(
          pieces::line(
              {}, i18n::tr("settings.privacy.face-after-tap"),
              settingToggle(ctx.faceOnRequest, {"lockscreen", "face_on_request"}, ctx), scale
          )
      );
      content.addChild(std::move(uses));
    }

    void addFingerPage(Flex& content, const SettingsPrivacyContext& ctx) {
      const float scale = ctx.scale;
      if (!ctx.fingerPresent) {
        addEmptyState(content, "fingerprint-off",
                      i18n::tr(ctx.fprintdMissing ? "settings.privacy.finger-no-fprintd"
                                                  : "settings.privacy.finger-unavailable"),
                      scale);
        return;
      }
      content.addChild(
          pieces::heading(
              i18n::tr("settings.privacy.fingers"), scale,
              plainButton(i18n::tr("settings.privacy.add-finger"), ButtonVariant::Default, scale, ctx.addFinger)
          )
      );
      auto fingers = pieces::pairs(scale);
      const std::string remove = i18n::tr("settings.privacy.remove");
      for (const auto& finger : ctx.fingers) {
        const std::string label = BiometricEnrollment::fingerLabel(finger);
        fingers->addChild(
            pieces::line(
                "fingerprint", label,
                actsOn(
                    dangerTextButton(
                        remove, scale, [removeFinger = ctx.removeFinger, finger] { removeFinger(finger); }
                    ),
                    remove, label
                ),
                scale
            )
        );
      }
      addPieces(content, std::move(fingers), ctx);
      addStatus(content, ctx);

      content.addChild(pieces::heading(i18n::tr("settings.privacy.finger-use-for"), scale));
      auto uses = pieces::pairs(scale);
      uses->addChild(
          pieces::line(
              {}, i18n::tr("settings.privacy.use-unlock"),
              settingToggle(ctx.fingerprintUnlock, {"lockscreen", "fingerprint"}, ctx), scale
          )
      );
      if (ctx.fingerAdminKnown) {
        uses->addChild(
            pieces::line(
                {}, i18n::tr("settings.privacy.use-admin"),
                ui::toggle({.checked = ctx.fingerAdmin, .scale = scale, .onChange = ctx.setFingerAdmin}), scale
            )
        );
      }
      content.addChild(std::move(uses));
    }

    void addRenamePage(Flex& content, const SettingsPrivacyContext& ctx, const std::string& from) {
      const float scale = ctx.scale;
      Flex* card = addCard(content, scale);
      auto draft = std::make_shared<std::string>(from);
      auto r = row(scale);
      r->addChild(title(i18n::tr("settings.privacy.face-name"), scale));
      auto submit = [rename = ctx.renameFace, from, draft] { rename(from, *draft); };
      r->addChild(ui::input({
          .value = from,
          .width = kFieldWidth * scale,
          .onChange = [draft](const std::string& text) { *draft = text; },
          .onSubmit = [submit](const std::string&) { submit(); },
      }));
      card->addChild(std::move(r));
      addStatus(content, ctx);
      auto actions = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::End, .gap = Style::spaceSm * scale,
                              .fillWidth = true});
      actions->addChild(plainButton(i18n::tr("common.actions.cancel"), ButtonVariant::Default, scale, ctx.back));
      actions->addChild(plainButton(i18n::tr("settings.privacy.save"), ButtonVariant::Primary, scale, submit));
      content.addChild(std::move(actions));
    }

    std::unique_ptr<Node> secretInput(std::string* value, float scale, std::function<void()> submit) {
      return ui::input({
          .value = *value,
          .passwordMode = true,
          .width = kFieldWidth * scale,
          .onChange = [value](const std::string& text) { *value = text; },
          .onSubmit = [submit = std::move(submit)](const std::string&) { submit(); },
      });
    }

    void addPasswordPage(Flex& content, const SettingsPrivacyContext& ctx) {
      const float scale = ctx.scale;
      PasswordDraft* draft = ctx.password;
      Flex* card = addCard(content, scale);
      const std::pair<const char*, std::string*> fields[] = {
          {"settings.privacy.password-current", &draft->current},
          {"settings.privacy.password-new", &draft->next},
          {"settings.privacy.password-verify", &draft->verify},
      };
      for (const auto& [key, value] : fields) {
        auto r = row(scale);
        r->addChild(title(i18n::tr(key), scale));
        r->addChild(secretInput(value, scale, ctx.changePassword));
        card->addChild(std::move(r));
      }
      addSettingsRowSeparators(*card, scale);
      if (!draft->status.empty()) {
        auto r = row(scale);
        r->addChild(ui::label({.text = draft->status, .fontSize = Style::fontSizeCaption * scale,
                               .color = colorSpecFromRole(draft->statusError ? ColorRole::DangerText
                                                                             : ColorRole::Label2)}));
        content.addChild(std::move(r));
      }
      auto actions = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::End, .gap = Style::spaceSm * scale,
                              .fillWidth = true});
      actions->addChild(plainButton(i18n::tr(draft->busy ? "settings.privacy.password-changing"
                                                         : "settings.privacy.password-change"),
                                    ButtonVariant::Primary, scale, draft->busy ? std::function<void()>([] {})
                                                                               : ctx.changePassword));
      content.addChild(std::move(actions));
    }

    // An app's own icon, or a plain window for a program that has none.
    std::unique_ptr<Node> iconOf(const std::string& app, const SettingsPrivacyContext& ctx) {
      auto icon = app.empty() ? nullptr : ctx.appIcon(app, Tokens::spaceP20 * ctx.scale);
      return icon != nullptr ? std::move(icon) : symbol("app-window", Tokens::spaceP20 * ctx.scale, ColorRole::Label2);
    }

    void addAccessPage(Flex& content, const SettingsPrivacyContext& ctx, const AccessKindView& kind) {
      const float scale = ctx.scale;
      if (kind.apps.empty()) {
        addEmptyState(content, kind.glyph, i18n::tr("settings.privacy.access-none"), scale);
        return;
      }
      auto card = group::card(scale);
      for (const auto& app : kind.apps) {
        std::unique_ptr<Node> action;
        if (kind.tokens) {
          action = dangerTextButton(
              i18n::tr("settings.privacy.remove"), scale,
              [set = ctx.setAccess, table = kind.table, id = app.id] { set(table, id, false); }
          );
        } else {
          action = ui::toggle({
              .checked = app.allowed,
              .scale = scale,
              .onChange = [set = ctx.setAccess, table = kind.table, id = app.id](bool on) { set(table, id, on); },
          });
        }
        auto row = group::row(app.id.empty() ? app.label : ctx.appName(app.id), std::move(action), scale);
        lead(*row, iconOf(app.id, ctx), scale);
        card->addChild(std::move(row));
      }
      group::rule(*card, scale);
      content.addChild(std::move(card));
      addStatus(content, ctx);
    }

    std::string countText(std::size_t n, std::string_view one, std::string_view many) {
      return n == 1 ? i18n::tr(one) : i18n::tr(many, "count", std::to_string(n));
    }

    namespace gs = global_shortcuts;

    std::string shortcutTitle(const gs::Shortcut& shortcut) {
      return shortcut.description.empty() ? shortcut.id : shortcut.description;
    }

    // One shortcut row: what it does, why it does not fire, and its keys or the button that fixes it.
    void addShortcutRow(Flex& card, const SettingsPrivacyContext& ctx, const gs::App& app, const gs::Shortcut& shortcut) {
      const float scale = ctx.scale;
      const auto* recording = std::get_if<gs::Recording>(&ctx.shortcuts->edit);
      const bool here = recording != nullptr && recording->app == app.id && recording->id == shortcut.id;
      using enum gs::Shortcut::Conflict;
      std::string note;
      bool bad = true;
      if (here && !recording->refused.empty()) {
        note = recording->holder.empty()
                   ? i18n::tr("settings.privacy.shortcuts-refused-reserved", "keys", recording->refused)
                   : i18n::tr("settings.privacy.shortcuts-refused-in-use", "keys", recording->refused, "app",
                              ctx.appName(recording->holder));
      } else if (here) {
        note = i18n::tr("settings.privacy.shortcuts-recording");
        bad = false;
      } else if (shortcut.conflict == Unassigned) {
        note = i18n::tr("settings.privacy.shortcuts-unassigned");
      } else if (shortcut.conflict == Disabled) {
        note = i18n::tr("settings.privacy.shortcuts-disabled");
      } else if (shortcut.conflict == Reserved) {
        note = i18n::tr("settings.privacy.shortcuts-reserved", "keys", shortcut.trigger);
      } else if (shortcut.conflict == InUse) {
        note = i18n::tr("settings.privacy.shortcuts-in-use", "keys", shortcut.trigger, "app",
                        shortcut.holder.empty() ? i18n::tr("settings.privacy.shortcuts-another-app")
                                                : ctx.appName(shortcut.holder));
      } else if (shortcut.source == gs::Shortcut::Source::Config) {
        note = i18n::tr("settings.privacy.shortcuts-set-by-you");
        bad = false;
      }

      auto r = row(scale);
      r->setGap(Style::spaceMd * scale);
      r->setMinHeight((note.empty() ? Tokens::sizeRow : Tokens::sizeRowTwo) * scale);
      r->addChild(ui::row({.width = Tokens::sizeSymbol * scale}));
      auto text = ui::column({.align = FlexAlign::Start, .flexGrow = 1.0F});
      text->addChild(ui::label({.text = shortcutTitle(shortcut), .fontSize = Style::fontSizeBody * scale,
                                .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1}));
      if (!note.empty()) {
        text->addChild(ui::label({.text = std::move(note), .fontSize = Tokens::typeFootnote.size * scale,
                                  .color = colorSpecFromRole(bad ? ColorRole::DangerText : ColorRole::Label2),
                                  .maxLines = 1}));
      }
      r->addChild(std::move(text));
      auto record = [event = ctx.shortcutEvent, app = app.id, id = shortcut.id] {
        event(gs::Record{.app = app, .id = id});
      };
      const bool keysShown = here || shortcut.conflict == None || shortcut.source == gs::Shortcut::Source::Config;
      if (keysShown && (here || !shortcut.trigger.empty())) {
        const bool refused = here && !recording->refused.empty();
        r->addChild(makeChordButton(refused ? recording->refused : shortcut.trigger, here,
                                    refused ? ColorRole::DangerText : here ? ColorRole::AccentText : ColorRole::Label2,
                                    scale, std::move(record)));
      } else {
        const bool unset = shortcut.conflict == Unassigned || shortcut.conflict == Disabled;
        r->addChild(plainButton(i18n::tr(unset ? "settings.privacy.shortcuts-set-keys"
                                               : "settings.privacy.shortcuts-choose-keys"),
                                ButtonVariant::Secondary, scale, std::move(record)));
      }
      card.addChild(std::move(r));
    }

    void addFailureRow(Flex& parent, const SettingsPrivacyContext& ctx, std::string text, std::string retryApp) {
      const float scale = ctx.scale;
      auto r = row(scale);
      r->setGap(Style::spaceSm * scale);
      r->addChild(symbol("alert-circle", Tokens::sizeSymbol * scale, ColorRole::DangerText));
      r->addChild(ui::label({.text = std::move(text), .fontSize = Tokens::typeFootnote.size * scale,
                             .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 2, .flexGrow = 1.0F}));
      r->addChild(plainButton(i18n::tr("settings.privacy.shortcuts-try-again"), ButtonVariant::Ghost, scale,
                              [event = ctx.shortcutEvent, app = std::move(retryApp)] {
                                event(gs::AskRemove{.app = app});
                              }));
      parent.addChild(std::move(r));
    }

    void addShortcutsPage(Flex& content, const SettingsPrivacyContext& ctx) {
      const float scale = ctx.scale;
      const gs::State& state = *ctx.shortcuts;
      if (state.load != gs::Load::Ready) {
        return;
      }
      using Kind = gs::State::Failure::Kind;
      if (state.apps.empty()) {
        addEmptyState(content, "keyboard", i18n::tr("settings.privacy.shortcuts-empty"), scale,
                      i18n::tr("settings.privacy.shortcuts-empty-body"),
                      plainButton(i18n::tr("settings.privacy.shortcuts-open-keyboard"), ButtonVariant::Secondary,
                                  scale, ctx.openKeyboardShortcuts));
        if (state.failure && state.failure->kind == Kind::RemoveAll) {
          addFailureRow(content, ctx, i18n::tr("settings.privacy.shortcuts-remove-all-failed"), {});
        }
        return;
      }
      content.addChild(ui::label({.text = i18n::tr("settings.privacy.shortcuts-intro"),
                                  .fontSize = Tokens::typeFootnote.size * scale,
                                  .color = colorSpecFromRole(ColorRole::Label2), .maxWidth = 620.0F * scale,
                                  .maxLines = 3}));

      // Cards start open up to 6 apps, and always while a shortcut does not work; a click flips the default.
      const bool manyApps = state.apps.size() > 6;
      for (const gs::App& app : state.apps) {
        const std::size_t bad = app.notWorking();
        const bool toggled = ctx.toggledShortcutApps != nullptr && ctx.toggledShortcutApps->contains(app.id);
        const bool open = (!manyApps || bad > 0) != toggled;
        Flex* card = addCard(content, scale);

        auto header = row(scale);
        header->setGap(Style::spaceMd * scale);
        header->setMinHeight(Tokens::sizeRowTwo * scale);
        const std::string name = ctx.appName(app.id);
        header->addChild(chevronButton(name, scale, [toggle = ctx.toggleShortcutApp, id = app.id] { toggle(id); },
                                       open ? "chevron-down" : "chevron-right"));
        if (auto icon = ctx.appIcon(app.id, Tokens::componentListAppIcon * scale); icon != nullptr) {
          header->addChild(std::move(icon));
        }
        auto text = ui::column({.align = FlexAlign::Start, .flexGrow = 1.0F});
        text->addChild(ui::label({.text = name, .fontSize = Tokens::typeHeadline.size * scale,
                                  .fontWeight = FontWeight::SemiBold, .color = colorSpecFromRole(ColorRole::Label1),
                                  .maxLines = 1}));
        auto meta = ui::row({.align = FlexAlign::Center, .gap = Style::spaceXs * scale});
        meta->addChild(ui::row({.fill = colorSpecFromRole(app.running ? ColorRole::Accent : ColorRole::Label3),
                                .radius = Tokens::componentListStatusDot * 0.5F * scale,
                                .width = Tokens::componentListStatusDot * scale,
                                .height = Tokens::componentListStatusDot * scale}));
        meta->addChild(makeLabel(
            i18n::tr(app.running ? "settings.privacy.shortcuts-running" : "settings.privacy.shortcuts-not-running")
                + " · "
                + countText(app.shortcuts.size(), "settings.privacy.shortcuts-one", "settings.privacy.shortcuts-many"),
            Tokens::typeFootnote.size * scale, colorSpecFromRole(ColorRole::Label2)
        ));
        if (bad > 0) {
          meta->addChild(makeLabel("· " + i18n::tr("settings.privacy.shortcuts-not-working", "count",
                                                   std::to_string(bad)),
                                   Tokens::typeFootnote.size * scale, colorSpecFromRole(ColorRole::DangerText)));
        }
        text->addChild(std::move(meta));
        header->addChild(std::move(text));
        header->addChild(dangerTextButton(i18n::tr("settings.privacy.shortcuts-remove"), scale,
                                          [event = ctx.shortcutEvent, id = app.id] { event(gs::AskRemove{.app = id}); }));
        card->addChild(std::move(header));

        if (open) {
          for (const gs::Shortcut& shortcut : app.shortcuts) {
            addShortcutRow(*card, ctx, app, shortcut);
          }
        }
        if (state.failure && state.failure->app == app.id) {
          if (state.failure->kind == Kind::Remove) {
            addFailureRow(*card, ctx, i18n::tr("settings.privacy.shortcuts-remove-failed", "app", name), app.id);
          } else {
            auto r = row(scale);
            r->addChild(ui::label({.text = i18n::tr("settings.privacy.shortcuts-save-failed"),
                                   .fontSize = Tokens::typeFootnote.size * scale,
                                   .color = colorSpecFromRole(ColorRole::DangerText), .maxLines = 2}));
            card->addChild(std::move(r));
          }
        }
        addSettingsRowSeparators(*card, scale);
      }

      if (state.failure && state.failure->kind == Kind::RemoveAll) {
        addFailureRow(content, ctx, i18n::tr("settings.privacy.shortcuts-remove-all-failed"), {});
      }
      auto end = ui::row({.justify = FlexJustify::End, .fillWidth = true});
      end->addChild(dangerTextButton(i18n::tr("settings.privacy.shortcuts-remove-all"), scale,
                                     [event = ctx.shortcutEvent] { event(gs::AskRemove{.app = {}}); }));
      content.addChild(std::move(end));
    }

    void addTrustedAppsPage(Flex& content, const SettingsPrivacyContext& ctx) {
      const float scale = ctx.scale;
      auto add = plainButton(i18n::tr("settings.privacy.screen-input-add"), ButtonVariant::Secondary, scale,
                             ctx.addTrustedApp);
      if (ctx.trustedApps->paths.empty()) {
        addEmptyState(content, "pointer", i18n::tr("settings.privacy.screen-input-none"), scale,
                      i18n::tr("settings.privacy.screen-input-body"), std::move(add));
        addStatus(content, ctx);
        return;
      }
      Flex& card = group::add(content, i18n::tr("settings.privacy.apps"), scale, std::move(add));
      for (const auto& path : ctx.trustedApps->paths) {
        auto row = group::row(
            std::filesystem::path(path).filename().string(),
            dangerTextButton(
                i18n::tr("settings.privacy.remove"), scale, [remove = ctx.removeTrustedApp, path] { remove(path); }
            ),
            scale, path
        );
        lead(*row, iconOf({}, ctx), scale);
        card.addChild(std::move(row));
      }
      group::rule(card, scale);
      addStatus(content, ctx);
      content.addChild(pieces::note(i18n::tr("settings.privacy.screen-input-note"), scale));
    }

    // One way to sign in: what it is, how it stands, and its page.
    void addWay(
        Flex& ways, std::string_view glyph, const std::string& name, std::string state, std::string_view kind,
        bool opens, const SettingsPrivacyContext& ctx
    ) {
      const float scale = ctx.scale;
      auto acts = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale});
      if (opens) {
        acts->addChild(
            chevronButton(name, scale, [open = ctx.openDetail, detail = "privacy:" + name + "\t" + std::string(kind)] {
              open(detail);
            })
        );
      }
      ways.addChild(
          pieces::app(
              symbol(glyph, Tokens::spaceP20 * scale, ColorRole::Label2), name, std::move(acts),
              ui::label({
                  .text = std::move(state),
                  .fontSize = Style::fontSizeCaption * scale,
                  .color = colorSpecFromRole(ColorRole::Label2),
                  .maxLines = 1,
                  .ellipsize = TextEllipsize::End,
              }),
              scale
          )
      );
    }

    void addSignIn(Flex& content, const SettingsPrivacyContext& ctx) {
      content.addChild(pieces::heading(i18n::tr("settings.privacy.ways"), ctx.scale));
      auto ways = pieces::thirds(ctx.scale);
      if (ctx.password != nullptr) {
        addWay(
            *ways, "key", i18n::tr("settings.privacy.password"), i18n::tr("settings.privacy.password-use"), "password",
            true, ctx
        );
      }
      const std::string unavailable = i18n::tr("settings.privacy.not-available");
      const std::string notSetUp = i18n::tr("settings.privacy.not-set-up");
      std::string face = ctx.facePresent ? notSetUp : unavailable;
      const bool faceReady = ctx.facePresent && !ctx.faces.empty();
      if (faceReady) {
        face = countText(ctx.faces.size(), "settings.privacy.faces-one", "settings.privacy.faces-many");
        if (ctx.faceUnlock && ctx.faceOnRequest) {
          face += " · " + i18n::tr("settings.privacy.on-tap");
        }
      }
      addWay(
          *ways, "face-id", i18n::tr("settings.privacy.face-unlock"), std::move(face), "face", ctx.biometricsKnown, ctx
      );
      const bool fingerReady = ctx.fingerPresent && !ctx.fingers.empty();
      addWay(
          *ways, "fingerprint", i18n::tr("settings.privacy.fingerprint"),
          fingerReady ? countText(ctx.fingers.size(), "settings.privacy.fingers-one", "settings.privacy.fingers-many")
                      : (ctx.fingerPresent ? notSetUp : unavailable),
          "finger", ctx.biometricsKnown, ctx
      );
      content.addChild(std::move(ways));

      const RowPieces rows(*ctx.factory, ctx.rows);
      const float scale = rows.scale();
      auto card = group::card(scale);
      const auto admin = [&](std::string_view key, bool on, const std::function<void(bool)>& set) {
        card->addChild(group::row(
            i18n::tr(key), ui::toggle({.checked = on, .scale = scale, .onChange = set}), scale
        ));
      };
      rows.control(*card, rows.row("lockscreen.face"), i18n::tr("settings.privacy.face-unlocks"));
      if (faceReady && ctx.faceAdminKnown) {
        admin("settings.privacy.face-admin", ctx.faceAdmin, ctx.setFaceAdmin);
      }
      rows.control(*card, rows.row("lockscreen.face_on_request"), i18n::tr("settings.lock-page.face-tap"));
      rows.control(*card, rows.row("lockscreen.fingerprint"), i18n::tr("settings.privacy.finger-unlocks"));
      if (fingerReady && ctx.fingerAdminKnown) {
        admin("settings.privacy.finger-admin", ctx.fingerAdmin, ctx.setFingerAdmin);
      }
      rows.control(
          *card, rows.row("lockscreen.allow_empty_password"), i18n::tr("settings.lock-page.empty-password")
      );
      if (const SettingEntry* row = rows.row("shell.password_style"); row != nullptr) {
        rows.control(*card, row, row->title);
      }
      if (group::hasRows(*card)) {
        group::rule(*card, scale);
        content.addChild(std::move(card));
      }
      addStatus(content, ctx);
    }

    // One thing apps may use: its name, and the icons of the apps that do.
    // What one kind of access is used by: a press anywhere on the tile opens its apps.
    void addUse(
        Flex& uses, std::string_view glyph, const std::string& name, const std::vector<std::string>& apps,
        const std::string& kind, bool loaded, bool asked, const SettingsPrivacyContext& ctx
    ) {
      constexpr std::size_t kIcons = 5;
      const float scale = ctx.scale;
      auto tile = pieces::piece(scale);
      tile->setGap(Tokens::spaceP4 * scale);
      auto top = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale, .fillWidth = true});
      top->addChild(symbol(glyph, Tokens::sizeSymbol * scale, ColorRole::Label2));
      top->addChild(ui::row({.flexGrow = 1.0F}));
      if (loaded) {
        top->addChild(chevronButton(
            name, scale, [open = ctx.openDetail, detail = "privacy:" + name + "\t" + kind] { open(detail); }
        ));
      }
      tile->addChild(std::move(top));
      tile->addChild(makeLabel(name, Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::Label1), FontWeight::SemiBold));
      if (loaded) {
        std::string count = !apps.empty()
            ? i18n::trp("settings.window.app-count", static_cast<long>(apps.size()))
            : i18n::tr(asked ? "settings.privacy.access-no-apps" : "settings.privacy.access-none");
        tile->addChild(
            makeLabel(std::move(count), Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::Label2))
        );
      }
      auto users =
          ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * scale, .minHeight = Tokens::spaceP24 * scale});
      for (std::size_t i = 0; i < std::min(apps.size(), kIcons); ++i) {
        users->addChild(iconOf(apps[i], ctx));
      }
      if (apps.size() > kIcons) {
        users->addChild(makeLabel(
            "+" + std::to_string(apps.size() - kIcons), Style::fontSizeCaption * scale,
            colorSpecFromRole(ColorRole::Label2)
        ));
      }
      tile->addChild(std::move(users));
      uses.addChild(std::move(tile));
    }

    // Where you are, by itself or as typed; then the screen time, and the way to faces and fingerprints.
    void addWhereAndTime(Flex& content, const SettingsPrivacyContext& ctx) {
      const float scale = ctx.scale;
      const RowPieces rows(*ctx.factory, ctx.rows);
      const SettingEntry* find = rows.row("location.auto_locate");
      const SettingEntry* city = rows.row("location.address");
      if (find != nullptr || city != nullptr) {
        Flex& where = group::add(content, i18n::tr("settings.privacy.where"), scale);
        rows.control(where, find, i18n::tr("settings.privacy.find-me"));
        const bool automatic = find != nullptr && std::get<ToggleSetting>(find->control).checked;
        if (!automatic) {
          rows.control(where, city, i18n::tr("settings.privacy.city"));
        } else {
          std::string found = ctx.foundCity.empty()
              ? i18n::tr(ctx.locationFailed ? "settings.privacy.city-unknown" : "settings.privacy.city-looking")
              : ctx.foundCity;
          auto value = makeLabel(std::move(found), Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::Label2));
          rows.add(where, group::row(i18n::tr("settings.privacy.city"), std::move(value), scale), {city});
        }
        group::rule(where, scale);
        content.addChild(pieces::note(i18n::tr("settings.privacy.where-note"), scale));
      }

      const SettingEntry* time = rows.row("shell.screen_time_enabled");
      const bool faces = static_cast<bool>(ctx.openSignIn);
      if (time == nullptr && !faces) {
        return;
      }
      Flex& counted = group::add(content, i18n::tr("settings.privacy.screen-time"), scale);
      if (time != nullptr) {
        rows.control(counted, time, i18n::tr("settings.privacy.count-apps"));
        const auto forget = std::ranges::find_if(ctx.rows, [](const SettingEntry* row) {
          return row->path.empty() && row->group == "screen-time";
        });
        auto acts = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale});
        const SettingEntry* reset = forget != ctx.rows.end() ? *forget : nullptr;
        if (reset != nullptr) {
          const auto& button = std::get<ButtonSetting>(reset->control);
          acts->addChild(group::button(button.label, ButtonVariant::Ghost, scale, button.action));
        }
        if (ctx.openScreenTime) {
          acts->addChild(
              group::button(i18n::tr("settings.privacy.screen-time"), ButtonVariant::Default, scale, ctx.openScreenTime)
          );
        }
        rows.add(counted, group::row(i18n::tr("settings.privacy.counted-so-far"), std::move(acts), scale), {reset});
      }
      if (faces) {
        auto link = group::link(
            i18n::tr("settings.privacy.faces-and-fingers"), i18n::tr("settings.pages.users-password"), scale, ctx.openSignIn
        );
        lead(*link, "user", scale);
        counted.addChild(std::move(link));
      }
      group::rule(counted, scale);
    }

  } // namespace

  void addSettingsPrivacy(Flex& content, const SettingsPrivacyContext& ctx) {
    const float scale = ctx.scale;
    // "privacy:<title>\t<kind>": the title shows in the page header, the kind picks the page.
    if (const auto tab = ctx.detail.find('\t'); ctx.detail.starts_with("privacy:") && tab != std::string::npos) {
      const std::string kind = ctx.detail.substr(tab + 1);
      if (kind == "face") {
        addFacePage(content, ctx);
      } else if (kind == "finger") {
        addFingerPage(content, ctx);
      } else if (kind == "password" && ctx.password != nullptr) {
        addPasswordPage(content, ctx);
      } else if (kind.starts_with("access:")) {
        const std::string table = kind.substr(7);
        if (const auto it = std::ranges::find(ctx.access, table, &AccessKindView::table); it != ctx.access.end()) {
          addAccessPage(content, ctx, *it);
        }
      } else if (kind == "global-shortcuts" && ctx.shortcuts != nullptr) {
        addShortcutsPage(content, ctx);
      } else if (kind == "trusted-apps" && ctx.trustedApps != nullptr
                 && ctx.trustedApps->load == TrustedAppsView::Load::Ready) {
        addTrustedAppsPage(content, ctx);
      } else if (kind == "rename") {
        addRenamePage(content, ctx, ctx.detail.substr(8, tab - 8));
      }
      return;
    }

    if (ctx.signIn) {
      addSignIn(content, ctx);
      return;
    }

    const bool shortcutsRow = ctx.shortcuts != nullptr && ctx.shortcuts->load == global_shortcuts::Load::Ready;
    const bool trustedRow = ctx.trustedApps != nullptr && ctx.trustedApps->load == TrustedAppsView::Load::Ready;
    if (!ctx.access.empty() || shortcutsRow || trustedRow) {
      content.addChild(pieces::heading(i18n::tr("settings.privacy.app-access"), scale));
      auto uses = std::make_unique<pieces::Grid>(3, Tokens::spaceP12 * scale, 160.0F * scale);
      for (const auto& kind : ctx.access) {
        std::vector<std::string> apps;
        for (const auto& app : kind.apps) {
          if (app.allowed) {
            apps.push_back(app.id);
          }
        }
        addUse(
            *uses, kind.glyph, i18n::tr(kind.titleKey), apps, "access:" + kind.table, kind.loaded, !kind.apps.empty(),
            ctx
        );
      }
      if (trustedRow) {
        addUse(
            *uses, "pointer", i18n::tr("settings.privacy.screen-input"), ctx.trustedApps->paths, "trusted-apps", true,
            !ctx.trustedApps->paths.empty(), ctx
        );
      }
      if (shortcutsRow) {
        std::vector<std::string> apps;
        for (const auto& app : ctx.shortcuts->apps) {
          apps.push_back(app.id);
        }
        addUse(
            *uses, "keyboard", i18n::tr("settings.privacy.global-shortcuts"), apps, "global-shortcuts", true,
            !apps.empty(), ctx
        );
      }
      content.addChild(std::move(uses));
      content.addChild(pieces::note(i18n::tr("settings.privacy.microphone-note"), scale));
    }

    addWhereAndTime(content, ctx);
  }

} // namespace settings
