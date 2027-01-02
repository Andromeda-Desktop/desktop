#include "i18n/i18n.h"
#include "store_pages.h"
#include "store_words.h"
#include "ui/builders.h"
#include "ui/style.h"
#include "util/string_utils.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <iterator>
#include <utility>

// What other people make of an app: its ratings on the app's page, all reviews on a page of their own, and the form
// for one's own.
namespace {

  constexpr float kForm = 460.0F;
  constexpr float kTextHeight = 120.0F;
  constexpr float kStar = 28.0F;
  // The bars and the quoted review stand side by side from this width.
  constexpr float kBeside = 600.0F;
  constexpr float kBars = 280.0F;
  constexpr float kBar = 6.0F;
  constexpr float kPlate = 122.0F;
  constexpr float kSide = 320.0F;
  constexpr float kTwoColumns = 760.0F;

  std::string tr(std::string_view key) { return i18n::tr("store.reviews." + std::string(key)); }

  std::int64_t now() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
  }

  // Letters as the service counts them.
  std::size_t letters(const std::string& text) {
    const std::string kept = StringUtils::trim(text);
    return static_cast<std::size_t>(std::ranges::count_if(kept, [](char c) { return (static_cast<unsigned char>(c) & 0xC0U) != 0x80U; }));
  }

  // Why a review cannot go out yet; empty when it can.
  std::string missing(const StoreDraft& draft) {
    if (draft.stars == 0) {
      return tr("missing-stars");
    }
    if (letters(draft.title) < 3) {
      return tr("missing-title");
    }
    if (letters(draft.title) > 70) {
      return tr("long-title");
    }
    if (letters(draft.text) < 15) {
      return tr("missing-text");
    }
    if (letters(draft.text) > 3000) {
      return tr("long-text");
    }
    if (letters(draft.who) < 1 || letters(draft.who) > 40) {
      return tr("missing-name");
    }
    return {};
  }

} // namespace

std::unique_ptr<Flex> StorePages::stars(double value, float size) {
  const float s = m_parts.scale();
  auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP2 * s});
  for (int star = 1; star <= 5; ++star) {
    const double over = value - (star - 1);
    const bool half = over >= 0.25 && over < 0.75;
    row->addChild(ui::glyph({.glyph = std::string(half ? "star-half-filled" : "star-filled"), .glyphSize = size * s,
                             .color = colorSpecFromRole(over >= 0.25 ? ColorRole::Label1 : ColorRole::Fill3)}));
  }
  return row;
}

std::unique_ptr<Flex> StorePages::standing(const StoreApp& app, bool wide) {
  const float s = m_parts.scale();
  StoreData& data = m_parts.data();
  const auto* ratings = data.ratings(app.id);
  const auto* downloads = data.downloads(app.id);
  // The line is there before the numbers are, so nothing moves when they come.
  auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * s, .minHeight = Tokens::typeBody.line * s});
  const bool rated = ratings != nullptr && ratings->has_value() && (*ratings)->count() > 0;
  if (rated) {
    auto score = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * s, .radius = Style::scaledRadius(Tokens::radiusR4, s)});
    score->setRowOutset(Tokens::spaceP4 * s);
    StoreParts::pressable(*score, tr("title"), ColorRole::Fill1, [this, id = app.id] {
      m_actions.go({.page = StoreRoute::Page::Reviews, .about = id});
    });
    score->addChild(ui::glyph({.glyph = std::string("star-filled"), .glyphSize = Tokens::sizeSymbolInline * s,
                               .color = colorSpecFromRole(ColorRole::Label1)}));
    score->addChild(m_parts.strong(store_words::rating((*ratings)->average()), Tokens::typeBody.size));
    score->addChild(m_parts.text(i18n::trp("store.reviews.from", static_cast<long>((*ratings)->count()),
                                           "number", store_words::count((*ratings)->count())),
                                 Tokens::typeBody.size, ColorRole::Label2));
    row->addChild(std::move(score));
  }
  // In a narrow window the line would run into how far an install is; the facts below have a count too.
  if (wide && downloads != nullptr && downloads->has_value() && (*downloads)->month > 0) {
    if (rated) {
      row->addChild(m_parts.text("·", Tokens::typeBody.size, ColorRole::Label2));
    }
    row->addChild(m_parts.text(i18n::trp("store.reviews.downloads", static_cast<long>((*downloads)->month),
                                         "number", store_words::count((*downloads)->month)),
                               Tokens::typeBody.size, ColorRole::Label2));
  }
  return row;
}

std::unique_ptr<Flex> StorePages::askOpinions(bool refused, float width) {
  const float s = m_parts.scale();
  StoreData& data = m_parts.data();
  if (refused) {
    auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * s});
    auto words = m_parts.text(tr("off"), Tokens::typeBody.size, ColorRole::Label2);
    words->setFlexGrow(1.0F);
    row->addChild(std::move(words));
    row->addChild(smallButton(tr("show"), [&data] { data.allowOpinions(true); }));
    return row;
  }
  auto box = m_parts.plate();
  box->setPadding(Tokens::spaceP16 * s);
  box->setGap(Tokens::spaceP8 * s);
  box->addChild(m_parts.strong(tr("question"), Tokens::typeHeadline.size));
  auto why = m_parts.text(tr("question-note"), Tokens::typeBody.size, ColorRole::Label2, 6);
  why->setLineHeight(Tokens::typeBody.line * s);
  why->setMaxWidth(width - 2.0F * Tokens::spaceP16 * s);
  box->addChild(std::move(why));
  auto buttons = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::End, .gap = Tokens::spaceP8 * s});
  buttons->setPadding(Tokens::spaceP4 * s, 0.0F, 0.0F, 0.0F);
  buttons->addChild(smallButton(tr("no"), [&data] { data.allowOpinions(false); }));
  buttons->addChild(smallButton(tr("show"), [&data] { data.allowOpinions(true); }));
  box->addChild(std::move(buttons));
  return box;
}

std::unique_ptr<Flex> StorePages::score(const StoreRatings& ratings) {
  const float s = m_parts.scale();
  auto box = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP24 * s});
  auto mean = ui::column({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * s});
  mean->addChild(m_parts.strong(store_words::rating(ratings.average()), 40.0F));
  mean->addChild(stars(ratings.average(), Tokens::sizeSymbolInline));
  mean->addChild(m_parts.text(i18n::trp("store.reviews.ratings", static_cast<long>(ratings.count()), "number",
                                        store_words::count(ratings.count())),
                              Tokens::typeFootnote.size, ColorRole::Label2));
  box->addChild(std::move(mean));
  auto bars = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * s, .flexGrow = 1.0F});
  for (std::size_t star = ratings.stars.size(); star > 0; --star) {
    auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
    auto name = m_parts.text(std::to_string(star), Tokens::typeFootnote.size, ColorRole::Label2);
    name->setMinWidth(Tokens::spaceP8 * s); // digits differ in width
    row->addChild(std::move(name));
    row->addChild(ui::progressBar({.fill = colorSpecFromRole(ColorRole::Label1), .track = colorSpecFromRole(ColorRole::Fill2),
                                   .radius = kBar * s / 2.0F,
                                   .progress = static_cast<float>(static_cast<double>(ratings.stars[star - 1]) /
                                                                  static_cast<double>(std::max<std::uint64_t>(ratings.count(), 1))),
                                   .height = kBar * s, .flexGrow = 1.0F}));
    bars->addChild(std::move(row));
  }
  box->addChild(std::move(bars));
  return box;
}

std::unique_ptr<Flex> StorePages::review(const std::string& id, const StoreReview& review, int lines, float width) {
  const float s = m_parts.scale();
  auto box = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * s});
  auto top = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
  top->addChild(stars(review.stars, Tokens::sizeSymbolInline));
  auto title = m_parts.strong(review.title, Tokens::typeBody.size);
  title->setFlexGrow(1.0F);
  top->addChild(std::move(title));
  top->addChild(m_parts.text(store_words::ago(review.at, now()), Tokens::typeFootnote.size, ColorRole::Label2));
  box->addChild(std::move(top));
  auto text = m_parts.text(review.text, Tokens::typeBody.size, ColorRole::Label1, lines);
  text->setLineHeight(Tokens::typeBody.line * s);
  text->setMaxWidth(width);
  box->addChild(std::move(text));
  auto end = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .minHeight = review.mine ? Tokens::sizeControlM * s : 0.0F});
  const std::string who = review.name.empty() ? tr("nobody") : review.name;
  auto by = m_parts.text(review.mine              ? i18n::tr("store.reviews.by-you", "name", who)
                         : review.version.empty() ? who
                                                  : i18n::tr("store.reviews.by", "name", who, "version", review.version),
                         Tokens::typeFootnote.size, ColorRole::Label2);
  by->setFlexGrow(1.0F);
  end->addChild(std::move(by));
  if (review.mine) {
    end->addChild(smallButton(tr("take-back"), [this, id] { m_actions.takeBack(id); }));
  }
  box->addChild(std::move(end));
  return box;
}

bool StorePages::mayWrite(const std::string& id) {
  StoreData& data = m_parts.data();
  const auto* ratings = data.ratings(id);
  return data.installed(id) != nullptr && !data.leaving(id) && ratings != nullptr && ratings->has_value() &&
      std::ranges::none_of((*ratings)->reviews, &StoreReview::mine);
}

void StorePages::ratings(Flex& page, const StoreApp& app, float width) {
  const float s = m_parts.scale();
  StoreData& data = m_parts.data();
  if (!StoreData::rated(app.id)) {
    return;
  }
  using Opinions = StoreData::Opinions;
  const Opinions opinions = data.opinions();
  if (opinions == Opinions::Unasked || opinions == Opinions::No) {
    page.addChild(askOpinions(opinions == Opinions::No, width));
    return;
  }
  const auto* known = data.ratings(app.id);
  if (known != nullptr && !known->has_value()) {
    return; // the service does not answer, so the page has no such part
  }
  if (known == nullptr) {
    if (opinions == Opinions::Yes) {
      // As high as the answer will most likely be, so the page does not jump.
      auto wait = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s});
      wait->addChild(m_parts.heading(tr("title")));
      auto plate = m_parts.plate();
      plate->setMinHeight(kPlate * s);
      wait->addChild(std::move(plate));
      page.addChild(std::move(wait));
    }
    return;
  }
  const StoreRatings& all = **known;
  const auto more = [this, id = app.id] { m_actions.go({.page = StoreRoute::Page::Reviews, .about = id}); };
  auto box = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s});
  box->addChild(m_parts.heading(tr("title"), {}, all.reviews.empty() ? std::string() : tr("all"), more));
  if (all.count() == 0 && all.reviews.empty()) {
    auto none = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * s, .minHeight = Tokens::sizeControlM * s});
    auto words = m_parts.text(tr("none"), Tokens::typeBody.size, ColorRole::Label2);
    words->setFlexGrow(1.0F);
    none->addChild(std::move(words));
    if (mayWrite(app.id)) {
      none->addChild(smallButton(tr("write"), [this, app] { m_actions.write(app); }));
    }
    box->addChild(std::move(none));
    page.addChild(std::move(box));
    return;
  }
  const bool beside = width >= kBeside * s && !all.reviews.empty();
  auto plate = m_parts.plate();
  plate->setPadding(Tokens::spaceP16 * s);
  auto both = beside ? ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP24 * s})
                     : ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP16 * s});
  const float inner = width - 2.0F * Tokens::spaceP16 * s;
  auto numbers = score(all);
  if (beside) {
    numbers->setMinWidth(kBars * s);
    numbers->setMaxWidth(kBars * s);
  }
  both->addChild(std::move(numbers));
  if (!all.reviews.empty()) {
    auto quoted = review(app.id, all.reviews.front(), 3, inner - (beside ? kBars * s + Tokens::spaceP24 * s : 0.0F));
    quoted->setFlexGrow(1.0F);
    both->addChild(std::move(quoted));
  }
  plate->addChild(std::move(both));
  box->addChild(std::move(plate));
  if (mayWrite(app.id)) {
    auto row = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::End});
    row->addChild(smallButton(tr("write"), [this, app] { m_actions.write(app); }));
    box->addChild(std::move(row));
  }
  page.addChild(std::move(box));
}

void StorePages::reviews(Flex& page, const std::string& id, float width) {
  const float s = m_parts.scale();
  StoreData& data = m_parts.data();
  const auto* known = data.page(id);
  const auto* ratings = data.opinions() == StoreData::Opinions::Yes ? data.ratings(id) : nullptr;
  if (known == nullptr || !known->has_value()) {
    return;
  }
  const StoreApp& app = (*known)->app;
  auto head = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP16 * s, .minWidth = width});
  head->addChild(m_parts.icon(app, Tokens::sizeControlXl));
  auto words = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP2 * s, .flexGrow = 1.0F});
  words->addChild(m_parts.strong(app.name, Tokens::typeLarge.size));
  words->addChild(m_parts.text(tr("title"), Tokens::typeBody.size, ColorRole::Label2));
  head->addChild(std::move(words));
  if (mayWrite(id)) {
    head->addChild(smallButton(tr("write"), [this, app] { m_actions.write(app); }));
  }
  page.addChild(std::move(head));
  if (data.opinions() != StoreData::Opinions::Yes) {
    page.addChild(askOpinions(data.opinions() == StoreData::Opinions::No, width));
    return;
  }
  if (ratings == nullptr) {
    return;
  }
  if (!ratings->has_value()) {
    page.addChild(m_parts.text(tr("silent"), Tokens::typeBody.size, ColorRole::Label2, 3));
    return;
  }
  // The columns of an app's own page: what people say, and beside it what it comes to.
  const bool wide = width >= kTwoColumns * s;
  const float side = wide ? kSide * s : width;
  const float main = wide ? width - side - Tokens::spaceP24 * s : width;
  auto numbers = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP12 * s, .minWidth = side, .maxWidth = side});
  auto plate = m_parts.plate();
  plate->setPadding(Tokens::spaceP16 * s);
  plate->addChild(score(**ratings));
  numbers->addChild(std::move(plate));

  auto list = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP16 * s, .minWidth = main, .maxWidth = main});
  if ((*ratings)->reviews.empty()) {
    list->addChild(m_parts.text(tr((*ratings)->count() == 0 ? "none" : "no-words"), Tokens::typeBody.size, ColorRole::Label2, 2));
  }
  bool first = true;
  for (const StoreReview& one : (*ratings)->reviews) {
    if (!std::exchange(first, false)) {
      list->addChild(line());
    }
    list->addChild(review(id, one, 40, main));
  }

  auto about = m_parts.plate();
  about->setPadding(Tokens::spaceP16 * s);
  about->setGap(Tokens::spaceP12 * s);
  auto note = m_parts.text(tr("about"), Tokens::typeFootnote.size, ColorRole::Label2, 6);
  note->setLineHeight(Tokens::typeFootnote.line * s);
  note->setMaxWidth(side - 2.0F * Tokens::spaceP16 * s);
  about->addChild(std::move(note));
  auto off = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::End});
  off->addChild(smallButton(tr("hide"), [&data] { data.allowOpinions(false); }));
  about->addChild(std::move(off));
  auto both = wide ? ui::row({.align = FlexAlign::Start, .gap = Tokens::spaceP24 * s})
                   : ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP24 * s});
  if (wide) {
    numbers->addChild(std::move(about));
    both->addChild(std::move(list));
    both->addChild(std::move(numbers));
  } else {
    both->addChild(std::move(numbers));
    both->addChild(std::move(list));
    both->addChild(std::move(about));
  }
  page.addChild(std::move(both));
}

std::unique_ptr<Node> StorePages::reviewForm(const std::shared_ptr<StoreDraft>& draft, float scale, StoreForm actions) {
  const float s = scale;
  auto box = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP12 * s, .padding = Tokens::spaceP16 * s, .width = kForm * s});
  box->addChild(m_parts.strong(i18n::tr("store.reviews.form", "name", draft->app.name), Tokens::typeTitle3.size));

  // The parts that follow what is typed, without building the form again: the fields keep their cursor.
  struct Parts {
    std::array<Button*, 5> stars{};
    Label* verdict = nullptr;
    Label* note = nullptr;
    Button* send = nullptr;
  };
  const auto parts = std::make_shared<Parts>();
  const auto sync = [parts, draft, changed = actions.changed] {
    for (std::size_t i = 0; i < parts->stars.size(); ++i) {
      parts->stars[i]->setGlyph(i < draft->stars ? "star-filled" : "star");
    }
    parts->verdict->setText(draft->stars == 0 ? std::string() : tr("star-" + std::to_string(draft->stars)));
    const std::string lacks = missing(*draft);
    parts->note->setText(draft->sending ? tr("sending") : !draft->failed.empty() ? draft->failed : lacks);
    parts->note->setColor(colorSpecFromRole(!draft->sending && !draft->failed.empty() ? ColorRole::DangerText : ColorRole::Label2));
    parts->send->setEnabled(lacks.empty() && !draft->sending);
    changed();
  };
  const auto typed = [draft, sync](std::string StoreDraft::* field) {
    return [draft, sync, field](const std::string& value) {
      (*draft).*field = value;
      draft->failed.clear();
      sync();
    };
  };

  auto rate = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * s, .minHeight = Tokens::sizeControlL * s});
  for (std::uint32_t star = 1; star <= 5; ++star) {
    Button* button = static_cast<Button*>(rate->addChild(ui::button({
        .glyph = std::string("star"), .glyphSize = 0.86F * kStar * s, .enabled = !draft->sending, .variant = ButtonVariant::Ghost,
        .tooltip = tr("star-" + std::to_string(star)), .minWidth = kStar * s, .padding = 0.0F, .radius = kStar * s / 2.0F,
        .width = kStar * s, .height = kStar * s,
        .onClick = [draft, sync, star] {
          draft->stars = star;
          draft->failed.clear();
          sync();
        },
        .configure = [star](Button& b) {
          b.setTabStop(true);
          b.inputArea()->setTabFocusKey("review.star-" + std::to_string(star));
        }})));
    parts->stars[star - 1] = button;
  }
  rate->addChild(ui::box({.width = Tokens::spaceP8 * s, .height = 1.0F}));
  parts->verdict = static_cast<Label*>(rate->addChild(m_parts.text({}, Tokens::typeBody.size, ColorRole::Label2)));
  box->addChild(std::move(rate));

  const auto field = [&](const char* key, std::string StoreDraft::* value, bool tall) {
    auto input = ui::input({.value = (*draft).*value, .placeholder = tr(key), .fontSize = Tokens::typeBody.size * s,
                            .controlHeight = (tall ? kTextHeight : Tokens::sizeControlL) * s, .enabled = !draft->sending,
                            .onChange = typed(value), .configure = [&](Input& i) {
                              i.setMultiline(tall);
                              if (tall) {
                                // A field's corners grow with its height (Input scales them); these stay as the others'.
                                i.setFrameRadius(Tokens::sizeControlL / kTextHeight * Tokens::radiusR8);
                              }
                              i.inputArea()->setTabFocusKey("review." + std::string(key));
                            }});
    return input;
  };
  box->addChild(field("form-title", &StoreDraft::title, false));
  box->addChild(field("form-text", &StoreDraft::text, true));
  box->addChild(field("form-name", &StoreDraft::who, false));
  auto told = m_parts.text(tr("form-note"), Tokens::typeFootnote.size, ColorRole::Label2, 5);
  told->setLineHeight(Tokens::typeFootnote.line * s);
  box->addChild(std::move(told));

  auto end = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
  auto note = m_parts.text({}, Tokens::typeFootnote.size, ColorRole::Label2, 2);
  note->setFlexGrow(1.0F);
  parts->note = static_cast<Label*>(end->addChild(std::move(note)));
  end->addChild(ui::button({.text = i18n::tr("store.cancel"), .fontSize = Tokens::typeBody.size * s, .controlHeight = Tokens::sizeControlM * s, .minWidth = 84.0F * s,
                            .radius = Tokens::sizeControlM * s / 2.0F, .onClick = actions.cancel,
                            .configure = [](Button& b) { b.setTabStop(true); }}));
  parts->send = static_cast<Button*>(end->addChild(
      ui::button({.text = tr("publish"), .fontSize = Tokens::typeBody.size * s, .controlHeight = Tokens::sizeControlM * s, .variant = ButtonVariant::Primary,
                  .minWidth = 84.0F * s, .radius = Tokens::sizeControlM * s / 2.0F, .onClick = actions.send,
                  .configure = [](Button& b) { b.setTabStop(true); }})
  ));
  box->addChild(std::move(end));
  sync();
  return box;
}
