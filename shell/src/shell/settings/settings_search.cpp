#include "shell/settings/settings_search.h"

#include "i18n/i18n.h"
#include "shell/settings/quick_setting.h"
#include "shell/settings/settings_content.h"
#include "shell/settings/settings_content_common.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_pages.h"
#include "shell/settings/settings_selection_style.h"
#include "ui/builders.h"
#include "ui/controls/flex.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "util/string_utils.h"

#include <algorithm>
#include <functional>
#include <memory>
#include <ranges>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace settings {
  namespace {

    // Shows at most this many results: a one-letter query matches hundreds of rows.
    constexpr std::size_t kMaxSearchResults = 50;

    // Lower is better: exact title, title prefix or a title named whole within the query ("dock position"), title
    // substring, config key, any other text.
    int matchRank(const SettingEntry& entry, std::string_view query) {
      const std::string title = StringUtils::toLower(entry.title);
      if (title == query) {
        return 0;
      }
      if (title.starts_with(query) || (' ' + std::string(query) + ' ').contains(' ' + title + ' ')) {
        return 1;
      }
      if (title.contains(query)) {
        return 2;
      }
      return StringUtils::toLower(settingEntryKey(entry)).contains(query) ? 3 : 4;
    }

    // Identity of a row across bars: the config path without the bar name.
    std::string barlessKey(const SettingEntry& entry) {
      auto path = entry.path;
      path[1].clear();
      std::string key = std::string(settingsSectionId(entry.section));
      for (const auto& part : path) {
        key += '.' + part;
      }
      return key + '/' + entry.title;
    }

    std::string resultCaption(const SearchHit& hit) {
      const auto& entry = *hit.entry;
      const auto& page = settingsPageForEntry(entry);
      std::string caption = i18n::tr(settingsPageLabelKey(page));
      if (!hit.bars.empty()) {
        caption += " / ";
        for (std::size_t i = 0; i < hit.bars.size(); ++i) {
          caption += (i == 0 ? "" : ", ") + hit.bars[i];
        }
      }
      if (!entry.group.empty() && !entry.group.starts_with('~')) {
        caption += " / " + i18n::tr("settings.navigation.groups." + entry.group);
      }
      return caption;
    }

    // The row's own control, as its page draws it but in one line; null where a change needs the page: text, lists,
    // colours, the sign-in rows of Privacy and Lock Screen, and a choice that rewrites other rows.
    std::unique_ptr<Node> makeResultControl(const SearchHit& hit, SettingsControlFactory& factory) {
      if (hit.bars.size() > 1 || !quickSetting(*hit.entry).has_value()) {
        return nullptr;
      }
      const auto* select = std::get_if<SelectSetting>(&hit.entry->control);
      if (select == nullptr) {
        return factory.makeEntryControl(*hit.entry);
      }
      if (select->groupedClears || select->groupedStash) {
        return nullptr;
      }
      SelectSetting menu = *select;
      menu.segmented = false;
      menu.tiles = false;
      menu.preferredWidth = 0.0F;
      return factory.makeSelect(menu, hit.entry->path);
    }

    void addResultRow(
        Flex& card, std::string_view glyph, const std::string& title, std::string caption, std::unique_ptr<Node> control,
        float scale, std::function<void()> open
    ) {
      Flex* row = page_rows::addTwoLineRow(card, glyph, title, std::move(caption), scale);
      if (control != nullptr) {
        row->addChild(std::move(control));
      }
      row->addChild(page_rows::chevronButton(title, scale, std::move(open)));
    }

    std::string placeCaption(const SettingsPlace& place) {
      const auto& page = *settingsPageFromId(place.part);
      const bool wholePage = place.label.empty() && place.part == page.id;
      return i18n::tr(wholePage ? settingsPageGroupLabelKey(page.group) : settingsPageLabelKey(page));
    }

  } // namespace

  std::vector<SearchHit> matchSettings(
      const std::vector<SettingEntry>& registry, const Config& config, std::string_view text
  ) {
    const std::string query = normalizedSettingQuery(text);
    std::vector<SearchHit> hits;
    std::unordered_map<std::string, std::size_t> barHitIndex;
    for (const auto& entry : registry) {
      if ((entry.visibleWhen && !entry.visibleWhen(config)) || !matchesNormalizedSettingQuery(entry, query)) {
        continue;
      }
      if (entry.section == SettingsSection::Bar && entry.path.size() >= 2 && entry.path[0] == "bar") {
        const auto [it, inserted] = barHitIndex.try_emplace(barlessKey(entry), hits.size());
        if (!inserted) {
          hits[it->second].bars.push_back(entry.path[1]);
          continue;
        }
        hits.push_back(SearchHit{&entry, matchRank(entry, query), {entry.path[1]}});
        continue;
      }
      hits.push_back(SearchHit{&entry, matchRank(entry, query), {}});
    }
    std::ranges::stable_sort(hits, {}, &SearchHit::rank);
    return hits;
  }

  std::vector<SearchResult>
  searchSettings(const std::vector<SettingEntry>& registry, const Config& config, std::string_view text) {
    std::vector<SearchResult> results;
    for (const PlaceHit& hit : matchPlaces(text)) {
      results.emplace_back(hit);
    }
    auto settingHits = matchSettings(registry, config, text);
    for (SearchHit& hit : settingHits) {
      results.emplace_back(std::move(hit));
    }
    std::ranges::stable_sort(results, {}, [](const SearchResult& result) {
      return std::visit([](const auto& hit) { return hit.rank; }, result);
    });
    return results;
  }

  std::size_t
  addSettingsSearchResults(Flex& content, const std::vector<SettingEntry>& registry, const SettingsContentContext& ctx) {
    const float scale = ctx.scale;
    const auto results = searchSettings(registry, ctx.config, ctx.searchQuery);
    SettingsControlFactory factory(ctx);
    Flex* body = nullptr;
    std::size_t count = 0;
    const bool truncated = results.size() > kMaxSearchResults;
    for (const auto& result : results | std::views::take(kMaxSearchResults)) {
      if (body == nullptr) {
        body = addSettingsGroupCard(content, {}, scale);
      }
      if (const auto* place = std::get_if<PlaceHit>(&result)) {
        const auto& page = *settingsPageFromId(place->place->part);
        addResultRow(
            *body, page.glyph, settingsPlaceTitle(*place->place), placeCaption(*place->place), nullptr, scale,
            [open = ctx.openPlace, target = place->place] { open(*target); }
        );
      } else {
        const auto& hit = std::get<SearchHit>(result);
        addResultRow(
            *body, settingsPageForEntry(*hit.entry).glyph, hit.entry->title, resultCaption(hit),
            makeResultControl(hit, factory), scale,
            [open = ctx.openSearchResult, entry = *hit.entry] { open(entry); }
        );
      }
      ++count;
    }
    if (body != nullptr) {
      addSettingsRowSeparators(*body, scale);
    }
    if (count == 0) {
      content.addChild(
          ui::column(
              {.align = FlexAlign::Center,
               .justify = FlexJustify::Center,
               .gap = Style::spaceSm * scale,
               .padding = (Style::spaceLg * 2.0F) * scale,
               .minHeight = metrics::kEmptyStateMinHeight * scale},
              makeLabel(
                  i18n::tr("settings.window.no-results"), Style::fontSizeHeader * scale,
                  colorSpecFromRole(ColorRole::Label1), FontWeight::Bold
              ),
              makeLabel(
                  i18n::tr("settings.window.no-results-hint"), Style::fontSizeBody * scale,
                  colorSpecFromRole(ColorRole::Label2)
              )
          )
      );
    }
    if (truncated) {
      content.addChild(makeLabel(
          i18n::tr("settings.window.search-truncated", "count", std::to_string(kMaxSearchResults)),
          Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::Label2)
      ));
    }
    return count;
  }

} // namespace settings
