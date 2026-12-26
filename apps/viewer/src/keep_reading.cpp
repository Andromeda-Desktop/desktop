#include "keep_reading.h"

#include "app/app_window.h"
#include "app/command_table.h"
#include "app/state_store.h"
#include "core/blocking_pool.h"
#include "core/deferred_call.h"
#include "core/input/keybind_matcher.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "render/core/texture_manager.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "render/scene/input_dispatcher.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/context_menu.h"
#include "ui/controls/image.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <future>
#include <glib.h>
#include <linux/input-event-codes.h>
#include <utility>

namespace viewer {

  namespace {
    constexpr Logger kLog("viewer");
    constexpr float kCoverWidth = 132.0F;
    constexpr float kCoverHeight = 180.0F;
    constexpr const float& kLabelGap = Tokens::spaceP12;
    constexpr const float& kInset = Tokens::spaceP24;
    constexpr const float& kColumnGap = Tokens::spaceP40;
    constexpr const float& kRowGap = Tokens::spaceP40;
    constexpr float kLine = 3.0F;
    constexpr std::chrono::milliseconds kFirstLook{50};
    constexpr float kRing = 2.0F;
    constexpr float kPaperAspect = 210.0F / 297.0F; // A4, until the page is known
    constexpr int kPicturePx = 384;                 // the long edge, for a cover at twice its size

    float rowHeight() { return kCoverHeight + kLabelGap + Tokens::typeBody.line + Tokens::typeFootnote.line; }

    std::string whenRead(std::int64_t time) {
      const auto then = static_cast<std::time_t>(time);
      const ReadOn on = readOn(then, std::time(nullptr));
      if (on == ReadOn::Today || on == ReadOn::Yesterday) {
        return i18n::tr(on == ReadOn::Today ? "viewer.keep-reading.today" : "viewer.keep-reading.yesterday");
      }
      const std::unique_ptr<GDateTime, decltype(&g_date_time_unref)> date(g_date_time_new_from_unix_local(time), g_date_time_unref);
      if (!date) {
        return {};
      }
      const std::unique_ptr<char, decltype(&g_free)> text(
          g_date_time_format(date.get(), on == ReadOn::ThisWeek ? "%A" : "%-e %B %Y"), g_free);
      return text ? text.get() : std::string();
    }

    std::string caption(const ReadingEntry& entry) {
      return entry.progress() > 0.0F
          ? i18n::tr("viewer.keep-reading.page", "page", std::min(entry.page + 1, entry.pages), "count", entry.pages)
          : whenRead(entry.time);
    }
  } // namespace

  KeepReading::KeepReading(AppWindow& window, StateStore& state, std::function<void(const std::filesystem::path&)> open)
      : m_window(window), m_state(state), m_open(std::move(open)) {}

  KeepReading::~KeepReading() = default;

  std::vector<ReadingEntry> KeepReading::remembered() const {
    std::vector<ReadingEntry> entries;
    const auto docs = m_state.get<nlohmann::json>("/viewer/documents", nlohmann::json::object());
    if (!docs.is_object()) {
      return entries;
    }
    for (const auto& [key, doc] : docs.items()) {
      try {
        if (doc.is_object() && doc.contains("path")) {
          entries.push_back({.key = key, .path = doc.at("path").get<std::string>(), .page = doc.value("page", std::size_t{0}),
                             .pages = doc.value("pages", std::size_t{0}), .time = doc.value("time", std::int64_t{0})});
        }
      } catch (const nlohmann::json::exception&) {
        continue; // another version's entry
      }
    }
    return entries;
  }

  void KeepReading::lookForGone() {
    if (m_looking) {
      return;
    }
    std::vector<std::filesystem::path> paths;
    for (ReadingEntry& entry : remembered()) {
      paths.push_back(std::move(entry.path));
    }
    if (paths.empty()) {
      return;
    }
    m_looking = true;
    const auto answer = std::make_shared<std::promise<std::set<std::filesystem::path>>>();
    BlockingPool::instance().run<std::set<std::filesystem::path>>(
        m_alive,
        [paths = std::move(paths), answer] {
          auto gone = goneFiles(paths);
          answer->set_value(gone);
          return gone;
        },
        [this](std::set<std::filesystem::path> gone) {
          m_looking = false;
          if (gone != m_gone) {
            m_gone = std::move(gone);
            m_window.requestRebuild();
          }
        });
    // A disk that is well answers at once, and the first picture is right already.
    if (auto first = answer->get_future(); !m_looked && first.wait_for(kFirstLook) == std::future_status::ready) {
      m_gone = first.get();
    }
    m_looked = true;
  }

  void KeepReading::detach() { m_covers.clear(); }

  std::unique_ptr<Node> KeepReading::build(float width, float height) {
    m_covers.clear();
    lookForGone();
    auto entries = readingList(remembered(), m_gone);
    if (entries.empty()) {
      return nullptr;
    }
    const float s = m_window.uiScale();
    const float inset = kInset * s;
    const float header = Tokens::sizeControlM * s;
    const float top = inset + header + Tokens::spaceP24 * s;
    const float room = width - 2.0F * inset;
    const CoverGrid grid = CoverGrid::fit(room, height - top - inset, kCoverWidth * s, rowHeight() * s, kColumnGap * s, kRowGap * s);

    auto root = ui::node({.width = width, .height = height});
    auto bar = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * s, .width = room, .height = header});
    bar->setPosition(inset, inset);
    bar->addChild(ui::label({.text = i18n::tr("viewer.keep-reading.title"), .fontSize = Tokens::typeTitle2.size * s,
                             .fontWeight = FontWeight::SemiBold, .maxLines = 1, .flexGrow = 1.0F}));
    bar->addChild(ui::button({.text = i18n::tr("viewer.commands.open"), .variant = ButtonVariant::Primary,
                              .onClick = [this] { m_window.commands().run("file.open"); }}));
    root->addChild(std::move(bar));

    m_covers.resize(std::min(entries.size(), grid.columns * grid.rows));
    // A label may reach into the room before the next cover, less a gap.
    const float labelWidth = grid.columns > 1 ? std::min(grid.step, (kCoverWidth + kColumnGap) * s) - Tokens::spaceP12 * s : room;
    for (std::size_t i = 0; i < m_covers.size(); ++i) {
      m_covers[i].entry = std::move(entries[i]);
      auto cover = buildCover(i, labelWidth);
      const auto column = static_cast<float>(i % grid.columns);
      const auto row = static_cast<float>(i / grid.columns);
      const float x = inset + column * grid.step;
      cover->setPosition(Style::rtl() ? width - x - cover->width() : x, top + row * (rowHeight() + kRowGap) * s);
      root->addChild(std::move(cover));
    }
    kLog.info("keep reading: {} of {} documents", m_covers.size(), entries.size());
    // The pictures need the renderer, which the next frame has.
    DeferredCall::callLaterIfAlive(m_alive, [this] { loadCovers(); });
    return root;
  }

  std::unique_ptr<Node> KeepReading::buildCover(std::size_t index, float labelWidth) {
    const float s = m_window.uiScale();
    const float w = kCoverWidth * s;
    Cover& cover = m_covers[index];
    const float radius = Style::scaledRadius(Tokens::radiusR4, s);
    auto area = ui::inputArea({.acceptedButtons = InputArea::buttonMask({BTN_LEFT, BTN_RIGHT}), .focusable = true, .tabStop = true,
                               .width = w, .height = rowHeight() * s});
    Accessible& accessible = area->accessibleState();
    accessible.role = AccessibleRole::Button;
    accessible.name = cover.entry.path.stem().string();
    accessible.description = caption(cover.entry);
    // Found again by its index: a change of the list builds every cover again.
    const auto change = [this, index](auto set) {
      if (index < m_covers.size()) {
        set(m_covers[index]);
        mark(m_covers[index]);
        m_window.invalidate();
      }
    };
    area->setOnEnter([change](const InputArea::PointerData&) { change([](Cover& c) { c.hovered = true; }); });
    area->setOnLeave([change] { change([](Cover& c) { c.hovered = false; }); });
    area->setOnFocusGain([change] { change([](Cover& c) { c.focused = InputDispatcher::focusVisible(); }); });
    area->setOnFocusLoss([change] { change([](Cover& c) { c.focused = false; }); });
    const auto open = [this, path = cover.entry.path] {
      DeferredCall::callLaterIfAlive(m_alive, [this, path] {
        detach(); // the document takes the covers' place
        m_open(path);
      });
    };
    area->setOnClick([this, open, key = cover.entry.key, node = area.get()](const InputArea::PointerData& data) {
      if (data.button == BTN_LEFT) {
        open();
      } else if (data.button == BTN_RIGHT) {
        float x = 0.0F;
        float y = 0.0F;
        Node::mapToScene(node, data.localX, data.localY, x, y);
        openMenu(key, x, y);
      }
    });
    area->setOnKeyDown([open](const InputArea::KeyData& key) {
      if (KeybindMatcher::matches(KeybindAction::Validate, key.sym, key.modifiers)) {
        open();
      }
    });

    auto card = ui::node({.out = &cover.card, .width = w, .height = kCoverHeight * s});
    card->addChild(ui::box({.out = &cover.paper, .fill = fixedColorSpec(rgbHex(0xFFFFFF)), .radius = radius}));
    card->addChild(ui::image({.out = &cover.picture, .fit = ImageFit::Cover, .radius = radius, .visible = false}));
    if (const float progress = cover.entry.progress(); progress > 0.0F) {
      auto line = ui::node({.out = &cover.line});
      const float full = w - 2.0F * Tokens::spaceP8 * s;
      const float thick = kLine * s;
      line->setSize(full, thick);
      line->addChild(ui::box({.fill = colorSpecFromRole(ColorRole::Shadow, 0.24F), .radius = thick / 2.0F, .width = full, .height = thick}));
      line->addChild(ui::box({.fill = colorSpecFromRole(ColorRole::Accent), .radius = thick / 2.0F,
                              .width = std::max(thick, full * progress), .height = thick}));
      card->addChild(std::move(line));
    }
    card->addChild(ui::box({.out = &cover.ring, .radius = radius}));
    area->addChild(std::move(card));

    float y = (kCoverHeight + kLabelGap) * s;
    const auto label = [&](std::string text, float size, float line, ColorRole color) {
      auto node = ui::label({.text = std::move(text), .fontSize = size * s, .color = colorSpecFromRole(color),
                             .width = labelWidth, .maxLines = 1, .ellipsize = TextEllipsize::Middle});
      node->setPosition(Style::rtl() ? w - labelWidth : 0.0F, y);
      y += line * s;
      area->addChild(std::move(node));
    };
    label(cover.entry.path.stem().string(), Tokens::typeBody.size, Tokens::typeBody.line, ColorRole::Label1);
    label(caption(cover.entry), Tokens::typeFootnote.size, Tokens::typeFootnote.line, ColorRole::Label2);
    place(cover, kPaperAspect);
    mark(cover);
    return area;
  }

  void KeepReading::place(Cover& cover, float aspect) {
    const float s = m_window.uiScale();
    const float w = std::min(kCoverWidth, kCoverHeight * aspect) * s;
    const float h = std::min(kCoverHeight, kCoverWidth / aspect) * s;
    // Every cover stands on its name, at the same edge.
    cover.card->setPosition(Style::rtl() ? kCoverWidth * s - w : 0.0F, kCoverHeight * s - h);
    cover.card->setSize(w, h);
    cover.paper->setSize(w, h);
    cover.picture->setSize(w, h);
    cover.ring->setSize(w, h);
    if (cover.line != nullptr) {
      cover.line->setPosition((w - cover.line->width()) / 2.0F, h - (Tokens::spaceP8 + kLine) * s);
      cover.line->setVisible(cover.line->width() < w);
    }
  }

  void KeepReading::mark(const Cover& cover) {
    const float s = m_window.uiScale();
    // Without an edge a white page is lost on the white card.
    cover.ring->setBorder(colorSpecFromRole(cover.focused || cover.hovered ? ColorRole::Accent : ColorRole::Separator),
                          cover.focused || cover.hovered ? kRing * s : std::max(1.0F, s / 2.0F));
  }

  void KeepReading::loadCovers() {
    std::string missing;
    for (Cover& cover : m_covers) {
      const std::string path = cover.entry.path.string();
      const auto known = m_pictures.find(path);
      if (known == m_pictures.end()) {
        if (missing.empty()) {
          missing = path;
        }
      } else if (known->second && !cover.picture->visible()) {
        const auto& pixels = *known->second;
        m_window.updateInPlace([&](Renderer& renderer) {
          if (cover.picture->setSourceRaw(renderer, pixels.rgba.data(), pixels.rgba.size(), pixels.width, pixels.height,
                                          pixels.width * 4, PixmapFormat::RGBA, true)) {
            cover.picture->setVisible(true);
            place(cover, static_cast<float>(pixels.width) / static_cast<float>(pixels.height));
          }
        });
      }
    }
    if (missing.empty() || m_loading) {
      return;
    }
    m_loading = true;
    using Pixels = thumbnail_pipeline::Pixels;
    BlockingPool::instance().run<std::optional<Pixels>>(
        m_alive, [missing] { return thumbnail_pipeline::resolve(missing, kPicturePx, thumbnail_pipeline::generate); },
        [this, missing](std::optional<Pixels> pixels) {
          m_loading = false;
          if (pixels && (pixels->width <= 0 || pixels->height <= 0)) {
            pixels.reset();
          }
          m_pictures.insert_or_assign(missing, std::move(pixels));
          loadCovers();
        });
  }

  void KeepReading::openMenu(const std::string& key, float sceneX, float sceneY) {
    enum : std::int32_t { kOpen = 1, kRemove, kClear };
    std::vector<ContextMenuControlEntry> entries{{.id = kOpen, .label = i18n::tr("viewer.commands.open-title")},
                                                 {.separator = true},
                                                 {.id = kRemove, .label = i18n::tr("viewer.keep-reading.remove")},
                                                 {.id = kClear, .label = i18n::tr("viewer.keep-reading.clear")}};
    m_window.openContextMenu(std::move(entries), sceneX, sceneY, [this, alive = std::weak_ptr(m_alive), key](std::int32_t item) {
      if (alive.expired()) {
        return;
      }
      if (item == kOpen) {
        const auto cover = std::ranges::find(m_covers, key, [](const Cover& c) { return c.entry.key; });
        if (cover != m_covers.end()) {
          DeferredCall::callLaterIfAlive(m_alive, [this, path = cover->entry.path] {
            detach();
            m_open(path);
          });
        }
      } else if (item == kRemove) {
        forget(key);
      } else if (item == kClear) {
        forget(std::nullopt);
      }
    });
  }

  void KeepReading::forget(const std::optional<std::string>& key) {
    auto docs = m_state.get<nlohmann::json>("/viewer/documents", nlohmann::json::object());
    if (key && docs.is_object()) {
      docs.erase(*key);
    } else {
      docs = nlohmann::json::object();
    }
    m_state.set("/viewer/documents", std::move(docs));
    detach(); // the covers are about to go
    m_window.requestRebuild();
  }

} // namespace viewer
