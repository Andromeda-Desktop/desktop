#include "dbus/andromeda/proxy_notices.h"
#include "dbus/network/inetwork_service.h"
#include "i18n/i18n.h"
#include "shell/settings/proxy_page.h"
#include "shell/settings/settings_content_network.h"
#include "shell/settings/settings_group.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_row_pieces.h"
#include "shell/settings/settings_selection_style.h"
#include "tokens/settings.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/controls/toggle.h"
#include "ui/style.h"

#include <algorithm>
#include <cctype>
#include <utility>

namespace settings {
  namespace {

    const float& kFieldWidth = Tokens::componentSettingsProxyFieldWidth;
    constexpr float kDisc = 32.0F;
    constexpr std::size_t kFirstNetworks = 8;

    std::string text(std::string_view key) { return i18n::tr("settings.proxy." + std::string(key)); }

    std::string kindText(ProxyKind kind) {
      switch (kind) {
      case ProxyKind::Https:
        return text("kind-https");
      case ProxyKind::Socks5:
        return text("kind-socks");
      case ProxyKind::SetupFile:
        return text("kind-setup-file");
      case ProxyKind::Http:
      case ProxyKind::Direct:
        break;
      }
      return text("kind-http");
    }

    std::string networkName(const std::vector<SavedNetwork>& networks, const std::string& uuid) {
      const auto found = std::ranges::find(networks, uuid, &SavedNetwork::uuid);
      return found != networks.end() ? found->name : text("removed-network");
    }

    // The service's words for what it refused, as a sentence.
    std::string errorText(const ProxyError& error) {
      if (!error.invalid || error.message.empty()) {
        return text("failed");
      }
      std::string words = error.message;
      words.front() = static_cast<char>(std::toupper(static_cast<unsigned char>(words.front())));
      return words;
    }

    // What the built page does to follow the model.
    using Updates = std::vector<std::function<void()>>;

    // Lives as long as the page that was built.
    class LiveMark final : public Node {
    public:
      [[nodiscard]] std::weak_ptr<const void> token() const { return m_token; }

    private:
      std::shared_ptr<const int> m_token = std::make_shared<int>(0);
    };

    void follow(Flex& content, ProxyPage& page, Updates updates) {
      auto mark = std::make_unique<LiveMark>();
      mark->setVisible(false);
      mark->setParticipatesInLayout(false);
      const auto shown = mark->token();
      content.addChild(std::move(mark));
      for (const auto& update : updates) {
        update();
      }
      page.setLive(shown, [updates = std::move(updates)] {
        for (const auto& update : updates) {
          update();
        }
      });
    }

    void present(Node& node, bool shown) {
      node.setVisible(shown);
      node.setParticipatesInLayout(shown);
    }

    Flex* addColumn(Flex& parent, float gap) {
      return static_cast<Flex*>(
          parent.addChild(ui::column({.align = FlexAlign::Stretch, .gap = gap, .fillWidth = true}))
      );
    }

    void clearChildren(Flex& column) {
      while (!column.children().empty()) {
        column.removeChild(column.children().back().get());
      }
    }

    std::unique_ptr<Label> words(std::string value, float size, ColorRole role, int lines = 3) {
      return ui::label({
          .text = std::move(value),
          .fontSize = size,
          .color = colorSpecFromRole(role),
          .maxLines = lines,
      });
    }

    std::unique_ptr<Node> rowRule(float scale) {
      return ui::separator(
          {.thickness = metrics::kRowSeparatorThickness * scale, .spacing = 0.0F, .gradientEdges = false}
      );
    }

    Button* addButton(Flex& row, std::string label, ButtonVariant variant, float scale, std::function<void()> press) {
      return static_cast<Button*>(row.addChild(group::button(std::move(label), variant, scale, std::move(press))));
    }

    std::unique_ptr<Flex> endRow(float scale) {
      return ui::row({
          .align = FlexAlign::Center,
          .justify = FlexJustify::End,
          .wrap = true,
          .gap = Tokens::spaceP8 * scale,
          .fillWidth = true,
      });
    }

    // A text field whose text is the model's `value`, also after the model changed by itself.
    std::unique_ptr<Input> field(
        Updates& updates, float scale, bool secret, std::string placeholder, std::function<std::string()> value,
        std::function<void(const std::string&)> typed, std::function<void()> submit = {}
    ) {
      Input* input = nullptr;
      auto built = ui::input({
          .out = &input,
          .value = value(),
          .placeholder = std::move(placeholder),
          .fontSize = Style::fontSizeBody * scale,
          .controlHeight = Tokens::sizeControlM * scale,
          .passwordMode = secret,
          .onChange = std::move(typed),
          .onSubmit = [submit = std::move(submit)](const std::string&) {
            if (submit) {
              submit();
            }
          },
      });
      updates.push_back([input, value = std::move(value)] {
        if (const std::string now = value(); input->value() != now) {
          input->setValue(now);
        }
      });
      return built;
    }

    std::unique_ptr<Flex>
    fieldRow(std::string title, std::unique_ptr<Input> input, float scale, std::string note = {}) {
      input->setSize(kFieldWidth * scale, Tokens::sizeControlM * scale);
      return group::row(std::move(title), std::move(input), scale, std::move(note));
    }

    void addAddress(Flex& content, const SettingsNetworkContext& ctx, Updates& updates) {
      const float scale = ctx.scale;
      ProxyPage* page = ctx.proxy;
      auto piece = pieces::piece(scale);
      piece->addChild(words(text("address-label"), Style::fontSizeBody * scale, ColorRole::Label1, 1));
      piece->addChild(field(
          updates, scale, false, {}, [page] { return page->address(); },
          [page](const std::string& typed) { page->typeAddress(typed); }, [page] { page->checkNow(); }
      ));
      Flex* answer = addColumn(*piece, Tokens::spaceP4 * scale);
      updates.push_back([page, answer, scale] {
        clearChildren(*answer);
        const auto line = [&](std::string value, ColorRole role) {
          answer->addChild(words(std::move(value), Style::fontSizeCaption * scale, role));
        };
        const auto& checked = page->checked();
        present(*answer, checked.has_value());
        if (!checked.has_value()) {
          return;
        }
        if (!checked->has_value()) {
          const ProxyError& error = checked->error();
          line(
              error.invalid ? errorText(error) : text("not-checked"),
              error.invalid ? ColorRole::DangerText : ColorRole::Label2
          );
          return;
        }
        const ProxyCheck& check = **checked;
        const std::string kind = kindText(check.kind);
        if (check.answers && check.reason == ProxyReason::None) {
          line(i18n::tr("settings.proxy.answers", "kind", kind), ColorRole::AccentText);
          if (check.wantsPassword) {
            line(text("needs-password"), ColorRole::Label2);
          }
          return;
        }
        line(kind, ColorRole::Label2);
        if (check.answers || check.reason == ProxyReason::SetupFile) {
          line(proxyReasonWords(check.reason), ColorRole::DangerText);
        } else {
          line(text(page->entry() != nullptr ? "no-answer-save" : "no-answer-add"), ColorRole::Label2);
        }
      });
      content.addChild(std::move(piece));
    }

    void addNetworks(Flex& content, const SettingsNetworkContext& ctx, Updates& updates) {
      const float scale = ctx.scale;
      ProxyPage* page = ctx.proxy;
      Flex& card = group::add(content, text("use-on"), scale);
      auto body = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * scale, .fillWidth = true});
      body->setPadding(Tokens::spaceP12 * scale, 0.0F);
      Flex* chips = addColumn(*body, 0.0F);
      auto* note = body->addChild(words(text("turns-on"), Style::fontSizeCaption * scale, ColorRole::Label2));
      card.addChild(std::move(body));
      // The chips are built anew only when one of them changed, so a focused one stays.
      auto drawn = std::make_shared<std::vector<std::pair<std::string, bool>>>();
      updates.push_back([page, chips, note, drawn, scale] {
        const std::vector<SavedNetwork> saved = page->networks();
        const std::vector<std::string> chosen = page->chosenNetworks();
        present(*note, !chosen.empty());

        std::vector<pieces::Chip> next{{.label = text("every"), .on = chosen.empty(), .press = [page] {
                                          page->chooseEveryNetwork();
                                        }}};
        const auto add = [&](const std::string& uuid, std::string name, bool on) {
          next.push_back({.label = std::move(name), .on = on, .press = [page, uuid] { page->toggleNetwork(uuid); }});
        };
        bool more = false;
        for (std::size_t i = 0; i < saved.size(); ++i) {
          const bool on = std::ranges::contains(chosen, saved[i].uuid);
          if (i < kFirstNetworks || on || page->form().allNetworks) {
            add(saved[i].uuid, saved[i].name, on);
          } else {
            more = true;
          }
        }
        for (const std::string& uuid : chosen) {
          if (!std::ranges::contains(saved, uuid, &SavedNetwork::uuid)) {
            add(uuid, text("removed-network"), true);
          }
        }
        if (more) {
          next.push_back({.label = text("show-all"), .press = [page] { page->showAllNetworks(); }});
        }

        std::vector<std::pair<std::string, bool>> shape;
        for (const pieces::Chip& chip : next) {
          shape.emplace_back(chip.label, chip.on);
        }
        if (shape == *drawn) {
          return;
        }
        *drawn = std::move(shape);
        clearChildren(*chips);
        chips->addChild(pieces::chips(std::move(next), scale));
      });
    }

    void addMore(Flex& content, const SettingsNetworkContext& ctx, Updates& updates) {
      const float scale = ctx.scale;
      ProxyPage* page = ctx.proxy;
      Flex& card = group::add(content, text("more"), scale);
      card.addChild(fieldRow(
          text("name"),
          field(
              updates, scale, false, {}, [page] { return page->name(); },
              [page](const std::string& typed) { page->typeName(typed); }
          ),
          scale
      ));

      Flex* ask = addColumn(card, 0.0F);
      ask->addChild(rowRule(scale));
      auto open = ui::row({.align = FlexAlign::Center});
      addButton(*open, text("sign-in-add"), ButtonVariant::Default, scale, [page] { page->openSignIn(); });
      ask->addChild(group::row(text("sign-in"), std::move(open), scale, text("sign-in-note")));

      Flex* signIn = addColumn(card, 0.0F);
      signIn->addChild(rowRule(scale));
      signIn->addChild(fieldRow(
          text("user"),
          field(
              updates, scale, false, {}, [page] { return page->user(); },
              [page](const std::string& typed) { page->typeUser(typed); }
          ),
          scale
      ));
      signIn->addChild(rowRule(scale));
      signIn->addChild(fieldRow(
          text("password"),
          field(
              updates, scale, true, {}, [page] { return page->form().password; },
              [page](const std::string& typed) { page->typePassword(typed); }
          ),
          scale
      ));
      auto* notes = addColumn(*signIn, 0.0F);
      notes->setPadding(Tokens::spaceP4 * scale, 0.0F);
      auto* unencrypted =
          notes->addChild(words(text("unencrypted"), Style::fontSizeCaption * scale, ColorRole::DangerText));
      auto* again = notes->addChild(words(text("reenter"), Style::fontSizeCaption * scale, ColorRole::Label2));

      card.addChild(rowRule(scale));
      card.addChild(fieldRow(
          text("direct"),
          field(
              updates, scale, false, {}, [page] { return page->direct(); },
              [page](const std::string& typed) { page->typeDirect(typed); }
          ),
          scale, text("direct-note")
      ));

      updates.push_back([page, ask, signIn, notes, unencrypted, again] {
        const ProxyEntry* saved = page->entry();
        const bool allowed = page->signInAllowed();
        const bool opened = page->form().signIn || (saved != nullptr && !saved->user.empty());
        present(*ask, allowed && !opened);
        present(*signIn, allowed && opened);
        const bool exposed = page->signInUnencrypted();
        const bool reenter = saved != nullptr && page->addressChanged() && !saved->user.empty();
        present(*unencrypted, exposed);
        present(*again, reenter);
        present(*notes, exposed || reenter);
      });
    }

    // The sign-in that the proxy of a setup file asks for.
    void addAsks(Flex& content, const SettingsNetworkContext& ctx, Updates& updates) {
      const float scale = ctx.scale;
      ProxyPage* page = ctx.proxy;
      auto piece = pieces::piece(scale);
      auto* title = static_cast<Label*>(piece->addChild(words({}, Style::fontSizeBody * scale, ColorRole::Label1, 2)));
      const auto user = [page] {
        const ProxyEntry* saved = page->entry();
        return page->form().askUser.value_or(saved != nullptr ? saved->user : std::string{});
      };
      piece->addChild(field(updates, scale, false, text("user"), user, [page](const std::string& typed) {
        page->typeAskUser(typed);
      }));
      piece->addChild(field(
          updates, scale, true, text("password"), [page] { return page->form().askPassword; },
          [page](const std::string& typed) { page->typeAskPassword(typed); }, [page] { page->signIn(); }
      ));
      auto* open = piece->addChild(words(text("unencrypted"), Style::fontSizeCaption * scale, ColorRole::DangerText));
      auto* failed =
          static_cast<Label*>(piece->addChild(words({}, Style::fontSizeCaption * scale, ColorRole::DangerText)));
      auto ends = endRow(scale);
      Button* send = addButton(*ends, text("sign-in-send"), ButtonVariant::Primary, scale, [page] { page->signIn(); });
      piece->addChild(std::move(ends));
      auto* shown = content.addChild(std::move(piece));

      updates.push_back([page, shown, title, open, failed, send] {
        const std::string asks = page->shownAsks();
        present(*shown, !asks.empty());
        const auto scheme = asks.find("://");
        title->setText(
            i18n::tr("settings.proxy.asks", "host", scheme == std::string::npos ? asks : asks.substr(scheme + 3))
        );
        present(*open, asks.starts_with("http://") || asks.starts_with("socks5://"));
        present(*failed, page->error().has_value());
        if (page->error().has_value()) {
          failed->setText(errorText(*page->error()));
        }
        send->setEnabled(!page->saving() && !page->form().askPassword.empty());
      });
    }

    // The proxy's state with its switch, at the top of its page.
    void addState(Flex& content, const SettingsNetworkContext& ctx, Updates& updates) {
      const float scale = ctx.scale;
      ProxyPage* page = ctx.proxy;
      auto top = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * scale, .fillWidth = true});
      auto* lead = static_cast<Flex*>(
          top->addChild(ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * scale, .flexGrow = 1.0F}))
      );
      Toggle* toggle = nullptr;
      top->addChild(
          ui::toggle({
              .out = &toggle,
              .checked = page->entry()->on,
              .scale = scale,
              .onChange = [page](bool on) {
                if (const ProxyEntry* saved = page->entry(); saved != nullptr) {
                  page->switchOn(saved->id, on);
                }
              },
          })
      );
      auto piece = pieces::piece(scale);
      piece->addChild(std::move(top));
      content.addChild(std::move(piece));

      updates.push_back([page, lead, toggle, scale] {
        const ProxyEntry* saved = page->entry();
        if (saved == nullptr) {
          return;
        }
        const ProxyStatus status = proxyStatus(*saved, page->networks());
        clearChildren(*lead);
        lead->addChild(
            ui::row(
                {.align = FlexAlign::Center,
                 .justify = FlexJustify::Center,
                 .fill = colorSpecFromRole(ColorRole::Fill2),
                 .radius = kDisc * 0.5F * scale,
                 .width = kDisc * scale,
                 .height = kDisc * scale},
                page_rows::symbol(
                    status.failing ? "alert-triangle" : "route", Tokens::sizeSymbol * scale, ColorRole::Label2
                )
            )
        );
        auto state = words(
            status.words, Style::fontSizeBody * scale, status.failing ? ColorRole::DangerText : ColorRole::Label1
        );
        state->setFlexGrow(1.0F);
        lead->addChild(std::move(state));
        toggle->setChecked(saved->on);
      });
    }

    // The error line and the buttons under a form.
    Flex* addActions(Flex& content, const SettingsNetworkContext& ctx, Updates& updates) {
      const float scale = ctx.scale;
      ProxyPage* page = ctx.proxy;
      auto* failed =
          static_cast<Label*>(content.addChild(words({}, Style::fontSizeCaption * scale, ColorRole::DangerText)));
      updates.push_back([page, failed] {
        // The sign-in block says its own.
        present(*failed, page->error().has_value() && page->shownAsks().empty());
        if (page->error().has_value()) {
          failed->setText(errorText(*page->error()));
        }
      });
      return static_cast<Flex*>(content.addChild(endRow(scale)));
    }

  } // namespace

  ProxyStatus proxyStatus(const ProxyEntry& proxy, const std::vector<SavedNetwork>& networks) {
    std::string names;
    bool connected = false;
    for (const std::string& uuid : proxy.networks) {
      names += (names.empty() ? "" : ", ") + networkName(networks, uuid);
      const auto found = std::ranges::find(networks, uuid, &SavedNetwork::uuid);
      connected = connected || (found != networks.end() && found->primary);
    }
    switch (proxy.state) {
    case ProxyState::InUse:
      return {.words = names.empty() ? text("in-use") : i18n::tr("settings.proxy.in-use-on", "networks", names)};
    case ProxyState::Waiting:
      return {
          .words = names.empty() || connected ? text("another") : i18n::tr("settings.proxy.waits", "networks", names)
      };
    case ProxyState::Failing:
      return {.words = proxyReasonWords(proxy.reason), .failing = true};
    case ProxyState::Off:
      break;
    }
    return {.words = text("off")};
  }

  void addProxyList(Flex& content, const SettingsNetworkContext& ctx) {
    ProxyPage* page = ctx.proxy;
    const ProxyList* list = page != nullptr ? page->list() : nullptr;
    if (list == nullptr) {
      return;
    }
    const float scale = ctx.scale;
    auto add = ui::button({
        .text = text("add"),
        .fontSize = Style::fontSizeBody * scale,
        .variant = ButtonVariant::Ghost,
        .minHeight = Tokens::sizeControlM * scale,
        .paddingV = 0.0F,
        .paddingH = Tokens::spaceP8 * scale,
        .radius = Style::scaledRadiusMd(scale),
        .onClick = [open = ctx.openDetail] { open(std::string(ProxyPage::kAddDetail)); },
    });
    auto palette = Button::defaultPalette(ButtonVariant::Ghost);
    for (auto* state : {&palette.normal, &palette.hover, &palette.pressed}) {
      state->label = colorSpecFromRole(ColorRole::AccentText);
    }
    add->setCustomPalette(palette);

    std::vector<std::string> notes;
    if (!list->proxies.empty() && list->foreignProxy.empty() && page->reopenNeeded()) {
      notes.push_back(text("reopen"));
    }
    if (!list->foreignProxy.empty()) {
      notes.push_back(i18n::tr("settings.proxy.foreign", "address", list->foreignProxy));
    }
    if (!list->foreignGnomeProxy.empty()) {
      notes.push_back(i18n::tr("settings.proxy.foreign-gnome", "address", list->foreignGnomeProxy));
    }
    if (list->unreadable) {
      notes.push_back(text("unreadable"));
    }

    if (list->proxies.empty()) {
      Flex* group = addColumn(content, metrics::kGroupNameGap * scale);
      group->addChild(group::name(text("title"), scale, std::move(add)));
      for (std::string& note : notes) {
        group->addChild(pieces::note(std::move(note), scale));
      }
      return;
    }

    Flex& card = group::add(content, text("title"), scale, std::move(add));
    const std::vector<SavedNetwork> networks = page->networks();
    for (const ProxyEntry& proxy : list->proxies) {
      const ProxyStatus status = proxyStatus(proxy, networks);
      auto ends = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * scale});
      ends->addChild(
          ui::toggle({
              .checked = proxy.on,
              .scale = scale,
              .onChange = [page, id = proxy.id](bool on) { page->switchOn(id, on); },
          })
      );
      ends->addChild(page_rows::chevronButton(proxy.name, scale, [open = ctx.openDetail, proxy] {
        open(std::string(ProxyPage::kProxyDetail) + proxy.name + "\t" + proxy.id);
      }));
      auto line = group::row(proxy.name, std::move(ends), scale, status.words);
      lead(*line, status.failing ? "alert-triangle" : "route", scale);
      card.addChild(std::move(line));
    }
    group::rule(card, scale);
    for (std::string& note : notes) {
      page_rows::addFootnote(card, std::move(note), scale);
    }
  }

  void addProxyAdd(Flex& content, const SettingsNetworkContext& ctx) {
    ProxyPage* page = ctx.proxy;
    Updates updates;
    addAddress(content, ctx, updates);
    addNetworks(content, ctx, updates);
    addMore(content, ctx, updates);
    Flex* ends = addActions(content, ctx, updates);
    addButton(*ends, text("cancel"), ButtonVariant::Default, ctx.scale, [page] { page->back(); });
    Button* add = addButton(*ends, text("add-action"), ButtonVariant::Primary, ctx.scale, [page] { page->add(); });
    updates.push_back([page, add] { add->setEnabled(page->canAdd()); });
    follow(content, *page, std::move(updates));
  }

  void addProxyDetails(Flex& content, const SettingsNetworkContext& ctx) {
    ProxyPage* page = ctx.proxy;
    const ProxyEntry* saved = page->entry();
    if (saved == nullptr) {
      page_rows::addEmptyState(content, "route", text("gone"), ctx.scale);
      return;
    }
    const std::string id = saved->id;
    const bool direct = saved->kind == ProxyKind::Direct;
    Updates updates;
    addState(content, ctx, updates);
    addAsks(content, ctx, updates);
    if (!direct) {
      addAddress(content, ctx, updates);
    }
    addNetworks(content, ctx, updates);
    addMore(content, ctx, updates);
    Flex* ends = addActions(content, ctx, updates);
    addButton(*ends, text("remove"), ButtonVariant::Destructive, ctx.scale, [page, id, confirm = ctx.confirm] {
      const ProxyEntry* now = page->entry();
      confirm(
          i18n::tr("settings.proxy.remove-title", "name", now != nullptr ? now->name : std::string{}),
          text("remove-body"), text("remove"), [page, id] { page->remove(id); }
      );
    });
    Button* save = addButton(*ends, text("save"), ButtonVariant::Primary, ctx.scale, [page] { page->save(); });
    updates.push_back([page, save] {
      present(*save, page->changed());
      save->setEnabled(page->canSave());
    });
    follow(content, *page, std::move(updates));
  }

} // namespace settings
