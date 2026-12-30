#include "shell/settings/settings_content_users.h"

#include "i18n/i18n.h"
#include "shell/settings/settings_content_common.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_group.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_row_pieces.h"
#include "shell/settings/settings_selection_style.h"
#include "tokens/settings.h"
#include "ui/builders.h"
#include "ui/controls/flex.h"
#include "ui/controls/image.h"
#include "ui/controls/input.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <functional>
#include <grp.h>
#include <optional>
#include <pwd.h>
#include <string>
#include <unistd.h>
#include <vector>

namespace settings {
  namespace {
    const float& kOwnPicture = Tokens::spaceP48;
    const float& kPicture = Tokens::spaceP32;

    using namespace page_rows;

    struct UserInfo {
      uid_t uid = 0;
      std::string login;
      std::string name;
      bool admin = false;
    };

    bool isAdmin(const passwd& pw) {
      int count = 64;
      std::vector<gid_t> groups(static_cast<std::size_t>(count));
      if (getgrouplist(pw.pw_name, pw.pw_gid, groups.data(), &count) < 0) {
        groups.resize(static_cast<std::size_t>(count));
        getgrouplist(pw.pw_name, pw.pw_gid, groups.data(), &count);
      }
      groups.resize(static_cast<std::size_t>(std::max(count, 0)));
      // Arch and Fedora use wheel; Debian and Ubuntu use sudo (older Ubuntu: admin).
      return std::ranges::any_of(std::array{"wheel", "sudo", "admin"}, [&](const char* name) {
        const ::group* g = getgrnam(name);
        return g != nullptr && std::ranges::contains(groups, g->gr_gid);
      });
    }

    // Login users: the uid range useradd gives people, and a real shell.
    std::vector<UserInfo> loginUsers() {
      constexpr uid_t kFirstUid = 1000;
      constexpr uid_t kLastUid = 60000;
      std::vector<UserInfo> users;
      setpwent();
      while (const passwd* pw = getpwent()) {
        const std::string shell = pw->pw_shell != nullptr ? pw->pw_shell : "";
        if (pw->pw_uid < kFirstUid || pw->pw_uid > kLastUid || shell.ends_with("nologin") || shell.ends_with("false")) {
          continue;
        }
        std::string gecos = pw->pw_gecos != nullptr ? pw->pw_gecos : "";
        gecos = gecos.substr(0, gecos.find(','));
        users.push_back(UserInfo{
            .uid = pw->pw_uid, .login = pw->pw_name, .name = gecos.empty() ? pw->pw_name : gecos, .admin = isAdmin(*pw)
        });
      }
      endpwent();
      return users;
    }

    // The account's picture in a circle; empty: the first letter of the name.
    std::unique_ptr<Node> pictureCircle(const SettingsUsersContext& ctx, float size) {
      if (ctx.renderer == nullptr || ctx.avatar.empty()) {
        return nullptr;
      }
      constexpr int kDecodeSize = 192;
      Image* image = nullptr;
      auto node = ui::image({
          .out = &image,
          .fit = ImageFit::Cover,
          .radius = size * 0.5F * ctx.scale,
          .width = size * ctx.scale,
          .height = size * ctx.scale,
      });
      if (image->load(*ctx.renderer, ctx.avatar, {.targetSize = kDecodeSize, .mipmap = true}) == ImageLoad::Failed) {
        return nullptr;
      }
      return node;
    }

    std::unique_ptr<Node> avatar(const UserInfo& user, float size, float scale) {
      // First UTF-8 character: a lead byte, then its continuation bytes.
      std::size_t length = user.name.empty() ? 0 : 1;
      while (length < user.name.size() && (static_cast<unsigned char>(user.name[length]) & 0xC0U) == 0x80U) {
        ++length;
      }
      const std::string initial = length == 0 ? std::string("?") : user.name.substr(0, length);
      return ui::row(
          {.align = FlexAlign::Center,
           .justify = FlexJustify::Center,
           .fill = frameColors().avatarFill,
           .radius = size * 0.5F * scale,
           .width = size * scale,
           .height = size * scale},
          makeLabel(initial, size * 0.45F * scale, frameColors().avatarInitial, FontWeight::SemiBold)
      );
    }

    std::string roleText(const UserInfo& user) {
      return i18n::tr(user.admin ? "settings.users.admin" : "settings.users.standard");
    }

    // Someone with an account: picture, name, and what they are here; `action` at the end.
    std::unique_ptr<Flex> person(
        std::unique_ptr<Node> picture, std::string name, std::string detail, std::unique_ptr<Node> action, float scale
    ) {
      auto copy = ui::column({.align = FlexAlign::Start, .gap = Tokens::spaceP2 * scale, .flexGrow = 1.0F});
      const auto say = [&](std::string text, float size, FontWeight weight, ColorRole color) {
        copy->addChild(
            ui::label({
                .text = std::move(text),
                .fontSize = size * scale,
                .fontWeight = weight,
                .color = colorSpecFromRole(color),
                .maxLines = 1,
                .ellipsize = TextEllipsize::End,
            })
        );
      };
      say(std::move(name), Style::fontSizeBody, FontWeight::SemiBold, ColorRole::Label1);
      say(std::move(detail), Style::fontSizeCaption, FontWeight::Normal, ColorRole::Label2);
      auto body = ui::row({.align = FlexAlign::Center, .gap = Style::spaceMd * scale, .flexGrow = 1.0F});
      body->addChild(std::move(picture));
      body->addChild(std::move(copy));
      if (action != nullptr) {
        body->addChild(std::move(action));
      }
      auto piece = pieces::line({}, {}, std::move(body), scale);
      piece->setPadding(Tokens::spaceP12 * scale, Tokens::spaceP16 * scale);
      return piece;
    }

    // Who you are, with the picture and the name to change; the name's field opens in the same card.
    void addOwnCard(Flex& content, const SettingsUsersContext& ctx, const RowPieces& rows, const UserInfo& self) {
      const float scale = ctx.scale;
      auto card = group::card(scale);
      auto top = ui::row(
          {.align = FlexAlign::Center,
           .gap = Tokens::spaceP12 * scale,
           .minHeight = 96.0F * scale,
           .fillWidth = true}
      );
      auto picture = pictureCircle(ctx, kOwnPicture);
      top->addChild(picture != nullptr ? std::move(picture) : avatar(self, kOwnPicture, scale));
      auto copy = ui::column({.align = FlexAlign::Start, .gap = Tokens::spaceP2 * scale, .flexGrow = 1.0F});
      copy->addChild(ui::label({
          .text = self.name,
          .fontSize = Tokens::typeTitle3.size * scale,
          .fontWeight = FontWeight::SemiBold,
          .color = colorSpecFromRole(ColorRole::Label1),
          .maxLines = 1,
          .ellipsize = TextEllipsize::End,
      }));
      copy->addChild(ui::label({
          .text = i18n::tr("settings.users.own-detail", "role", roleText(self), "login", self.login),
          .fontSize = Style::fontSizeCaption * scale,
          .color = colorSpecFromRole(ColorRole::Label2),
          .maxLines = 1,
          .ellipsize = TextEllipsize::End,
      }));
      top->addChild(std::move(copy));
      const SettingEntry* row = rows.row("shell.avatar_path");
      if (row != nullptr) {
        top->addChild(group::button(
            i18n::tr("settings.users.change-picture"), ButtonVariant::Default, scale, ctx.choosePicture
        ));
      }
      const bool editing = rows.opened(ctx.parts, "edit-name", {});
      if (ctx.rename && !editing) {
        top->addChild(group::button(
            i18n::tr("settings.users.edit-name"), ButtonVariant::Default, scale,
            [open = ctx.parts.open, rebuild = ctx.parts.rebuild] {
              *open = "edit-name";
              rebuild();
            }
        ));
      }
      if (row != nullptr) {
        rows.add(*card, std::move(top), {row});
      } else {
        card->addChild(std::move(top));
      }
      if (ctx.rename && editing) {
        auto field = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale});
        Input* input = nullptr;
        auto name = ui::input({
            .out = &input,
            .value = self.name,
            .width = Tokens::componentSettingsControl * scale,
            .onSubmit = [rename = ctx.rename](const std::string& text) { rename(text); },
        });
        field->addChild(std::move(name));
        field->addChild(group::button(
            i18n::tr("common.actions.cancel"), ButtonVariant::Ghost, scale,
            [open = ctx.parts.open, rebuild = ctx.parts.rebuild] {
              open->clear();
              rebuild();
            }
        ));
        field->addChild(group::button(
            i18n::tr("settings.users.save"), ButtonVariant::Primary, scale,
            [rename = ctx.rename, input] { rename(input->value()); }
        ));
        card->addChild(group::row(i18n::tr("settings.users.full-name"), std::move(field), scale, ctx.renameError));
        group::rule(*card, scale);
      }
      content.addChild(std::move(card));
    }

    std::unique_ptr<Node> formInput(
        std::string value, std::string placeholder, bool password, float scale, std::function<void(std::string)> onChange,
        std::function<void()> onSubmit
    ) {
      constexpr float kFieldWidth = 240.0F;
      return ui::input({
          .value = std::move(value),
          .placeholder = std::move(placeholder),
          .passwordMode = password,
          .width = kFieldWidth * scale,
          .onChange = [onChange = std::move(onChange)](const std::string& text) { onChange(text); },
          .onSubmit = [onSubmit = std::move(onSubmit)](const std::string&) { onSubmit(); },
      });
    }

    void addFormRow(Flex& card, std::string_view label, std::unique_ptr<Node> control, float scale) {
      auto r = row(scale);
      r->addChild(title(std::string(label), scale));
      r->addChild(std::move(control));
      card.addChild(std::move(r));
    }

    void addNewUserPage(Flex& content, const SettingsUsersContext& ctx) {
      const float scale = ctx.scale;
      NewUserDraft* draft = ctx.draft;
      Flex* card = addCard(content, scale);
      // The account name follows the full name until the user types in it; the input is set in place, as a
      // rebuild per key would drop the focus.
      auto login = formInput(draft->login, {}, false, scale, [draft](std::string t) {
        draft->login = std::move(t);
        draft->loginEdited = true;
      }, ctx.create);
      auto* loginInput = static_cast<Input*>(login.get());
      addFormRow(*card, i18n::tr("settings.users.full-name"),
                 formInput(draft->fullName, {}, false, scale, [draft, loginInput](std::string t) {
                   draft->fullName = std::move(t);
                   if (!draft->loginEdited) {
                     draft->login = loginFromName(draft->fullName);
                     loginInput->setValue(draft->login);
                   }
                 }, ctx.create),
                 scale);
      addFormRow(*card, i18n::tr("settings.users.account-name"), std::move(login), scale);
      addFormRow(*card, i18n::tr("settings.users.account-type"),
                 ui::segmented({
                     .options = std::vector<ui::SegmentedOption>{
                         ui::SegmentedOption{.label = i18n::tr("settings.users.standard")},
                         ui::SegmentedOption{.label = i18n::tr("settings.users.administrator")}},
                     .selectedIndex = draft->admin ? std::size_t{1} : std::size_t{0},
                     .scale = scale,
                     .onChange = [draft](std::size_t index) { draft->admin = index == 1; },
                 }),
                 scale);
      addSettingsRowSeparators(*card, scale);

      Flex* secret = addCard(content, scale);
      addFormRow(*secret, i18n::tr("settings.users.password"),
                 formInput(draft->password, {}, true, scale, [draft](std::string t) { draft->password = std::move(t); },
                           ctx.create),
                 scale);
      addFormRow(*secret, i18n::tr("settings.users.verify"),
                 formInput(draft->verify, {}, true, scale, [draft](std::string t) { draft->verify = std::move(t); },
                           ctx.create),
                 scale);
      addSettingsRowSeparators(*secret, scale);

      auto actions = ui::row({.align = FlexAlign::Center, .gap = Style::spaceSm * scale, .fillWidth = true});
      const std::string status = draft->busy ? i18n::tr("settings.users.creating") : draft->error;
      actions->addChild(ui::label({
          .text = status,
          .fontSize = Style::fontSizeCaption * scale,
          .color = colorSpecFromRole(draft->busy ? ColorRole::Label2 : ColorRole::DangerText),
          .maxLines = 2,
          .flexGrow = 1.0F,
      }));
      if (!draft->busy) {
        actions->addChild(plainButton(i18n::tr("common.actions.cancel"), ButtonVariant::Ghost, scale, ctx.back));
        actions->addChild(plainButton(i18n::tr("settings.users.create"), ButtonVariant::Primary, scale, ctx.create));
      }
      content.addChild(std::move(actions));
    }

    void addUserPage(Flex& content, const SettingsUsersContext& ctx, const std::vector<UserInfo>& users) {
      const float scale = ctx.scale;
      const std::string_view key = std::string_view(ctx.detail).substr(5);
      const auto tab = key.find('\t');
      const uid_t uid = tab == std::string_view::npos ? 0 : static_cast<uid_t>(std::stoul(std::string(key.substr(tab + 1))));
      const auto user = std::ranges::find(users, uid, &UserInfo::uid);
      if (tab == std::string_view::npos || user == users.end() || uid == getuid()) {
        return;
      }
      content.addChild(
          person(avatar(*user, kOwnPicture, scale), user->name, user->login + " · " + roleText(*user), nullptr, scale)
      );

      auto actions = ui::row({.align = FlexAlign::Center, .gap = Style::spaceSm * scale, .fillWidth = true});
      const std::string status = ctx.deleteBusy ? i18n::tr("settings.users.creating") : ctx.deleteError;
      actions->addChild(ui::label({
          .text = status,
          .fontSize = Style::fontSizeCaption * scale,
          .color = colorSpecFromRole(ctx.deleteError.empty() ? ColorRole::Label2 : ColorRole::DangerText),
          .maxLines = 2,
          .flexGrow = 1.0F,
      }));
      if (!ctx.deleteBusy) {
        actions->addChild(plainButton(i18n::tr("settings.users.delete-ellipsis"), ButtonVariant::Destructive, scale,
                                      [confirm = ctx.confirmDelete, uid, login = user->login] { confirm(uid, login); }));
      }
      content.addChild(std::move(actions));
    }

  } // namespace

  std::string loginFromName(const std::string& fullName) {
    std::string login;
    for (const char c : fullName.substr(0, fullName.find(' '))) {
      const auto u = static_cast<unsigned char>(c);
      if (std::isalnum(u) != 0 && u < 0x80U) {
        login.push_back(static_cast<char>(std::tolower(u)));
      }
    }
    return validLogin(login) ? login : std::string{};
  }

  bool validLogin(const std::string& login) {
    constexpr std::size_t kMaxLogin = 32;
    if (login.empty() || login.size() > kMaxLogin || std::islower(static_cast<unsigned char>(login[0])) == 0) {
      return false;
    }
    return std::ranges::all_of(login, [](char c) {
      return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
    });
  }

  void addSettingsUsers(Flex& content, const SettingsUsersContext& ctx) {
    const float scale = ctx.scale;
    if (ctx.detail.starts_with("users:") && ctx.draft != nullptr) {
      addNewUserPage(content, ctx);
      return;
    }
    const auto users = loginUsers();
    if (ctx.detail.starts_with("user:")) {
      addUserPage(content, ctx, users);
      return;
    }
    const uid_t me = getuid();
    const RowPieces rows(*ctx.factory, ctx.rows);
    if (!ctx.others) {
      if (const auto self = std::ranges::find(users, me, &UserInfo::uid); self != users.end()) {
        addOwnCard(content, ctx, rows, *self);
      }
      return;
    }

    const bool screens = ctx.loginScreens.size() >= 2 && ctx.switchLoginScreen;
    std::unique_ptr<Node> fewer;
    if (screens) {
      fewer = rows.more(ctx.parts, "people-more", i18n::tr("settings.users.login-screen"));
    }
    Flex& others = group::add(content, i18n::tr("settings.users.others"), scale, std::move(fewer));
    for (const auto& user : users) {
      if (user.uid == me) {
        continue;
      }
      std::unique_ptr<Flex> person;
      if (ctx.deleteUser) {
        person = group::link(
            user.name, roleText(user), scale,
            [open = ctx.openDetail, detail = "user:" + user.name + "\t" + std::to_string(user.uid)] { open(detail); }
        );
      } else {
        person = group::row(user.name, nullptr, scale, roleText(user));
      }
      lead(*person, "user", scale);
      others.addChild(std::move(person));
    }
    if (!group::hasRows(others)) {
      others.addChild(group::row(i18n::tr("settings.users.none"), nullptr, scale));
    }
    if (ctx.draft != nullptr) {
      others.addChild(group::row(
          i18n::tr("settings.users.new-user"),
          plainButton(
              i18n::tr("settings.users.add"), ButtonVariant::Default, scale,
              [open = ctx.openDetail] { open("users:" + i18n::tr("settings.users.new-user")); }
          ),
          scale
      ));
    }

    if (screens && rows.opened(ctx.parts, "people-more", {})) {
      std::vector<std::string> labels;
      std::vector<std::string> units;
      std::optional<std::size_t> selected;
      for (const auto& [unit, name] : ctx.loginScreens) {
        if (unit == ctx.activeLoginScreen) {
          selected = units.size();
        }
        units.push_back(unit);
        labels.push_back(name);
      }
      others.addChild(
          group::row(
              i18n::tr("settings.users.login-screen"),
              ui::select({
                  .options = std::move(labels),
                  .selectedIndex = selected,
                  .clearSelection = !selected.has_value(),
                  .fontSize = Style::fontSizeBody * scale,
                  .controlHeight = Style::controlHeight * scale,
                  .glyphSize = Style::fontSizeBody * scale,
                  .width = settings::metrics::kSelectWidth * scale,
                  .height = Style::controlHeight * scale,
                  .onSelectionChanged =
                      [set = ctx.switchLoginScreen, units = std::move(units)](std::size_t index, std::string_view) {
                        if (index < units.size()) {
                          set(units[index]);
                        }
                      },
              }),
              scale
          )
      );
      if (!ctx.loginScreenStatus.empty()) {
        content.addChild(
            pieces::note(ctx.loginScreenStatus, scale, ctx.loginScreenError ? ColorRole::DangerText : ColorRole::Label2)
        );
      }
    }
    group::rule(others, scale);
  }

} // namespace settings
