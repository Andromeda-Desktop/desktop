#include "i18n/i18n.h"
#include "store_pages.h"
#include "render/scene/accessible.h"
#include "store_words.h"
#include "ui/builders.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <string_view>
#include <utility>

namespace {

  constexpr float kWide = 720.0F;
  constexpr float kBadge = 36.0F;

  std::string tr(std::string_view key) { return i18n::tr("store.origins." + std::string(key)); }

  std::string apps(const StoreOrigin& origin) {
    return i18n::trp("store.origins.apps", static_cast<long>(origin.apps), "number", store_words::grouped(origin.apps));
  }

  std::string hostOf(const std::string& address) {
    const std::size_t from = address.find("://");
    const std::size_t at = from == std::string::npos ? 0 : from + 3;
    return address.substr(at, address.find('/', at) - at);
  }

  std::string failure(const std::string& reason) {
    constexpr std::array<std::string_view, 5> kKnown{"link", "fingerprint", "known", "network", "runner"};
    return tr("failed." + (std::ranges::contains(kKnown, reason) ? reason : std::string("other")));
  }

} // namespace

void StorePages::origins(Flex& page, float width) {
  const float s = m_parts.scale();
  StoreData& data = m_parts.data();
  title(page, tr("title"), {});
  const StoreData::Origins* known = data.origins();
  if (known == nullptr) {
    return;
  }
  const float wide = std::min(width, kWide * s);
  const auto held = [&](std::unique_ptr<Flex> part) {
    part->setMaxWidth(wide);
    part->setMinWidth(wide);
    auto row = ui::row({.align = FlexAlign::Start});
    row->addChild(std::move(part));
    page.addChild(std::move(row));
  };
  const auto place = [&](const std::string& name, const std::string& about, std::unique_ptr<Node> control) {
    auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * s, .minHeight = Tokens::spaceP64 * s});
    auto badge = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center, .fill = colorSpecFromRole(ColorRole::Fill3),
                          .radius = Style::scaledRadius(Tokens::radiusR8, s), .width = kBadge * s, .height = kBadge * s});
    badge->addChild(m_parts.strong(name.substr(0, 1), Tokens::typeHeadline.size));
    row->addChild(std::move(badge));
    auto words = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP2 * s, .flexGrow = 1.0F});
    words->addChild(m_parts.text(name, Tokens::typeBody.size, ColorRole::Label1));
    words->addChild(m_parts.text(about, Tokens::typeFootnote.size, ColorRole::Label2, 2));
    row->addChild(std::move(words));
    row->addChild(std::move(control));
    return row;
  };
  const auto group = [&](const std::string& name, std::vector<std::unique_ptr<Flex>> rows) {
    if (rows.empty()) {
      return;
    }
    auto box = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s});
    box->addChild(m_parts.text(name, Tokens::typeFootnote.size, ColorRole::Label2));
    auto plate = m_parts.plate();
    plate->setPadding(Tokens::spaceP4 * s, Tokens::spaceP16 * s);
    for (std::size_t i = 0; i < rows.size(); ++i) {
      if (i > 0) {
        plate->addChild(line());
      }
      plate->addChild(std::move(rows[i]));
    }
    box->addChild(std::move(plate));
    held(std::move(box));
  };
  const auto switched = [&](const StoreOrigin& origin) {
    const std::string about = i18n::tr("store.origins." + origin.id, "apps", apps(origin));
    return place(origin.name, about,
                 ui::toggle({.checkedImmediate = origin.on, .scale = s,
                             .onChange = [&data, id = origin.id](bool on) { data.setOrigin(id, on); },
                             .configure = [&origin](Toggle& t) { t.accessibleState().name = origin.name; }}));
  };
  std::vector<std::unique_ptr<Flex>> forLinux;
  std::vector<std::unique_ptr<Flex>> forAndroid;
  for (const StoreOrigin& origin : known->places) {
    (origin.id == "f-droid" ? forAndroid : forLinux).push_back(switched(origin));
  }
  const bool android = !forAndroid.empty();
  group(tr("linux"), std::move(forLinux));
  group(tr("android"), std::move(forAndroid));
  std::vector<std::unique_ptr<Flex>> own;
  for (const StoreOrigin& origin : known->own) {
    own.push_back(place(origin.name, hostOf(origin.id) + " · " + apps(origin),
                        smallButton(tr("remove"), [&data, id = origin.id] { data.removeCatalogue(id); })));
  }
  group(tr("own"), std::move(own));
  if (android) {
    std::unique_ptr<Node> paste = m_parts.text(tr("adding"), Tokens::typeBody.size, ColorRole::Label2);
    if (!data.addingCatalogue()) {
      paste = smallButton(tr("paste"), m_actions.pasteCatalogue);
    }
    std::vector<std::unique_ptr<Flex>> add;
    add.push_back(place(tr("add"), data.originFailure().empty() || !data.failedToAdd() ? tr("add-note") : failure(data.originFailure()), std::move(paste)));
    // No badge: it is no place yet.
    (void)add.front()->removeChild(add.front()->children().front().get());
    group(tr("more"), std::move(add));
  }
  if (!data.originFailure().empty() && !data.failedToAdd()) {
    auto failed = m_parts.text(failure(data.originFailure()), Tokens::typeFootnote.size, ColorRole::DangerText, 3);
    failed->setMaxWidth(wide);
    page.addChild(std::move(failed));
  }
  auto note = m_parts.text(tr("note"), Tokens::typeFootnote.size, ColorRole::Label2, 3);
  note->setMaxWidth(wide);
  page.addChild(std::move(note));
}
