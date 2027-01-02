#include "shell/editor/widget_gallery.h"

#include "core/deferred_call.h"
#include "core/files/resource_paths.h"
#include "design_tokens.h"
#include "render/animation/animation_manager.h"
#include "render/backend/render_backend.h"
#include "render/render_context.h"
#include "render/render_target.h"
#include "render/scene/node.h"
#include "shell/desktop/cards/widget_card.h"
#include "shell/desktop/clock_model.h"
#include "shell/desktop/desktop_widget.h"
#include "shell/desktop/desktop_widget_factory.h"
#include "shell/desktop/desktop_widget_settings_registry.h"
#include "shell/desktop/glass_clock_widget.h"
#include "tokens/desktop_edit.h"
#include "ui/builders.h"
#include "util/plugin_id.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>

using desktop_widgets::WidgetBox;
using desktop_widgets::WidgetSize;

struct WidgetGallery::Drawn {
  // Both before the widget and its nodes. ~Node cancels its animations.
  AnimationManager animations;
  // An image gives its texture back to the renderer of this target as it goes.
  std::unique_ptr<RenderTarget> target;
  std::unique_ptr<DesktopWidget> widget;
  std::unique_ptr<Node> root;
  Still still;
  bool stale = true;
};

WidgetGallery::WidgetGallery(Host host) : m_host(std::move(host)) {}

WidgetGallery::~WidgetGallery() { close(); }

// A preview shows made-up facts, so a private widget can look as it does once it is allowed.
desktop_edit::WidgetSettings WidgetGallery::previewOf(desktop_edit::WidgetSettings settings) const {
  if (m_side == editor::Side::LockScreen) {
    settings.insert_or_assign(std::string(desktop_edit::kShowLocked), true);
  }
  return settings;
}

void WidgetGallery::open(editor::Side side) {
  m_side = side;
  m_filter = desktop_edit::GalleryFilter::ForYou;
  m_query.clear();
  reload();
}

void WidgetGallery::close() {
  m_open.reset();
  m_pending = false;
  m_offers.clear();
  m_drawing = false;
  m_wanted.clear();
  if (!m_stills.empty() || !m_samples.empty()) {
    (void)m_host.renderContext.backend().makeCurrentNoSurface();
    m_stills.clear();
    m_samples.clear();
  }
}

void WidgetGallery::reload() {
  close();
  m_open = std::make_shared<int>(0);
  m_plugins.clear();
  // Nothing says whether a plugin's widget shows something private.
  if (m_side == editor::Side::Desktop) {
    for (const auto& option : desktop_settings::desktopWidgetTypeOptions()) {
      if (scripting::isValidPluginEntryId(option.value)) {
        m_plugins.push_back({option.value, option.label});
      }
    }
  }
  m_available.clear();
  const DesktopWidgetFactory* factory = m_host.factory();
  for (const desktop_edit::CatalogueEntry& entry : desktop_edit::catalogue()) {
    const std::string type(entry.type);
    const bool known = std::ranges::contains(
        desktop_settings::desktopWidgetTypeSpecs(), entry.type, &desktop_settings::DesktopWidgetTypeSpec::type
    );
    const bool here = m_side == editor::Side::Desktop || entry.lock != desktop_edit::OnLock::No;
    const auto settings = previewOf(entry.previewSettings);
    if (factory != nullptr && known && here
        && (factory->createCard(type, settings, 1.0F, entry.defaultSize) != nullptr
            || factory->create(type, settings, 1.0F) != nullptr)) {
      m_available.push_back(type);
    }
  }
  m_filters = desktop_edit::galleryFilters(
      [this](const desktop_edit::CatalogueEntry& entry) { return offered(entry.type); }, m_plugins
  );
  update();
}

void WidgetGallery::setFilter(desktop_edit::GalleryFilter filter) {
  m_filter = filter;
  update();
}

void WidgetGallery::setQuery(std::string_view query) {
  m_query = query;
  update();
}

bool WidgetGallery::offered(std::string_view type) const { return std::ranges::contains(m_available, type); }

void WidgetGallery::update() {
  m_offers = desktop_edit::galleryOffers(
      m_filter, m_query, [this](const desktop_edit::CatalogueEntry& entry) { return offered(entry.type); }, m_plugins
  );
}

std::vector<float> WidgetGallery::widths() const {
  const float scale = m_host.uiScale();
  const desktop_widgets::GridSpec grid{.scale = scale};
  const WidgetBox small = desktop_widgets::boxOf(grid, {}, WidgetSize::Small);
  const WidgetBox medium = desktop_widgets::boxOf(grid, {}, WidgetSize::Medium);
  // Every preview is as high as the strip: a large widget is drawn at half the size of a small one.
  const float shrink = Tokens::componentDesktopEditPreviewHeight * scale / small.height;
  std::vector<float> widths;
  for (const desktop_edit::Offer& offer : m_offers) {
    const bool wide = offer.entry != nullptr && offer.size == WidgetSize::Medium;
    widths.push_back(std::round((wide ? medium : small).width * shrink));
  }
  return widths;
}

const WidgetGallery::Still* WidgetGallery::still(const std::string& key) const {
  const auto it = m_stills.find(key);
  return it != m_stills.end() ? &it->second->still : nullptr;
}

void WidgetGallery::request() {
  if (m_pending || m_open == nullptr) {
    return;
  }
  m_pending = true;
  // Outside every surface's frame.
  DeferredCall::callLaterIfAlive(m_open, [this] { renderStills(); });
}

void WidgetGallery::restyle() {
  for (auto& [key, drawn] : m_stills) {
    drawn->stale = true;
  }
  if (!m_samples.empty()) {
    (void)m_host.renderContext.backend().makeCurrentNoSurface();
    m_samples.clear();
    m_host.changed();
  }
  request();
}

const WidgetGallery::Still* WidgetGallery::sample(
    const std::string& key, const GridWidgetState& widget, const desktop_widgets::WidgetExtent& box, float part
) {
  if (const auto it = m_samples.find(key); it != m_samples.end()) {
    return &it->second->still;
  }
  if (m_open == nullptr || std::ranges::contains(m_wanted, key, &std::pair<std::string, Subject>::first)) {
    return nullptr;
  }
  const desktop_edit::CatalogueEntry* entry = desktop_edit::entryOf(widget.type);
  const float scale = m_host.uiScale();
  m_wanted.emplace_back(
      key,
      Subject{
          .type = widget.type,
          .settings = widget.settings,
          .shape = desktop_edit::shapeOf(widget),
          .plain = entry != nullptr && entry->still,
          .box = {box.width * scale, box.height * scale},
          .width = std::max(1.0F, box.width * scale * part),
          .height = std::max(1.0F, box.height * scale * part),
      }
  );
  if (!m_drawing) {
    m_drawing = true;
    DeferredCall::callLaterIfAlive(m_open, [this] { drawWanted(); });
  }
  return nullptr;
}

// One in each turn of the loop, so that a strip full of them never holds a frame up.
void WidgetGallery::drawWanted() {
  const Shown shown = m_host.shown();
  if (shown.target == nullptr || m_host.factory() == nullptr || m_wanted.empty()) {
    m_drawing = false;
    m_wanted.clear();
    return;
  }
  auto [key, subject] = std::move(m_wanted.front());
  m_wanted.pop_front();
  m_host.renderContext.makeCurrent(*shown.target);
  auto it = m_samples.find(key);
  if (it == m_samples.end()) {
    it = m_samples.emplace(key, nullptr).first;
    // A picture that was still loading is there.
    it->second = make(std::move(subject), shown.contentScale, [this, key] {
      const auto drawn = m_samples.find(key);
      if (drawn == m_samples.end() || drawn->second == nullptr || std::exchange(drawn->second->stale, true)) {
        return;
      }
      m_wanted.emplace_back(key, Subject{});
      if (!std::exchange(m_drawing, true)) {
        DeferredCall::callLaterIfAlive(m_open, [this] { drawWanted(); });
      }
    });
  }
  if (Drawn& drawn = *it->second; drawn.stale && drawn.widget != nullptr) {
    render(drawn);
  }
  if (!m_wanted.empty()) {
    DeferredCall::callLaterIfAlive(m_open, [this] { drawWanted(); });
    return;
  }
  m_drawing = false;
  m_host.changed();
}

WidgetGallery::Subject WidgetGallery::subjectOf(const desktop_edit::Offer& offer, float width) const {
  const float scale = m_host.uiScale();
  const float height = Tokens::componentDesktopEditPreviewHeight * scale;
  const WidgetBox box = desktop_widgets::boxOf({.scale = scale}, {}, offer.size);
  auto settings = previewOf(offer.previewSettings());
  if (offer.type == "photo") {
    // With no picture every shape would show the same empty frame.
    settings.insert_or_assign("path", paths::assetPath("andromeda-wallpaper.png").string());
  }
  // A clock has no size of a card: it fills the slot.
  const bool clock = desktop_clock::drawn(offer.type, settings);
  return {
      .type = offer.type,
      .settings = std::move(settings),
      .shape = offer.size,
      .plain = offer.entry->still,
      .box = clock ? desktop_widgets::WidgetExtent{width, height}
                   : desktop_widgets::WidgetExtent{box.width, box.height},
      .width = width,
      .height = height,
  };
}

// One in each turn of the loop, as drawWanted().
void WidgetGallery::renderStills() {
  m_pending = false;
  const Shown shown = m_host.shown();
  if (shown.target == nullptr || m_host.factory() == nullptr) {
    return;
  }
  m_host.renderContext.makeCurrent(*shown.target);
  const std::vector<float> slots = widths();
  for (std::size_t i = 0; i < m_offers.size(); ++i) {
    const desktop_edit::Offer& offer = m_offers[i];
    if (offer.entry == nullptr) {
      continue;
    }
    auto it = m_stills.find(offer.key());
    const bool missing = it == m_stills.end();
    if (missing) {
      it = m_stills.emplace(offer.key(), nullptr).first;
      it->second = make(subjectOf(offer, slots[i]), shown.contentScale, [this, key = offer.key()] {
        if (const auto drawn = m_stills.find(key); drawn != m_stills.end() && drawn->second != nullptr) {
          drawn->second->stale = true;
          request();
        }
      });
    }
    Drawn& drawn = *it->second;
    const bool draws = drawn.stale && drawn.widget != nullptr;
    if (draws) {
      render(drawn);
    }
    if (missing || draws) {
      m_stillsChanged = true;
      request();
      return;
    }
  }
  if (std::exchange(m_stillsChanged, false)) {
    m_host.changed();
  }
}

std::unique_ptr<WidgetGallery::Drawn>
WidgetGallery::make(Subject subject, float contentScale, std::function<void()> stale) {
  const DesktopWidgetFactory& factory = *m_host.factory();
  const float scale = m_host.uiScale();
  auto drawn = std::make_unique<Drawn>();
  Still& still = drawn->still;
  still.width = subject.width;
  still.height = subject.height;
  auto& [type, settings, shape, plain, box, width, height] = subject;
  auto widget = factory.createCard(type, settings, scale, shape);
  if (auto* card = dynamic_cast<desktop_cards::WidgetCard*>(widget.get()); card != nullptr) {
    card->showSample();
    card->setBox(box.width, box.height);
    card->setGlassDrawn(true);
  } else if (dynamic_cast<DesktopGlassClock*>(widget.get()) != nullptr) {
    // A still has no backdrop to make glass of.
    settings.insert_or_assign("material", std::string("solid"));
    widget = factory.createCard(type, settings, scale, shape);
    auto* solid = static_cast<DesktopGlassClock*>(widget.get());
    solid->showSample();
    solid->setBox(box.width, box.height);
    solid->setPlace(box.width, box.height, {0.0F, 0.0F, box.width, box.height});
  } else if (plain) {
    widget = factory.create(type, settings, scale);
    if (widget != nullptr) {
      widget->showSample();
      widget->setGridBox(box.width, box.height);
      widget->setEditorPreview(true);
    }
  } else {
    widget.reset();
  }
  if (widget == nullptr) {
    return drawn;
  }
  widget->setUpdateCallback(stale);
  widget->setLayoutCallback(stale);
  widget->setRedrawCallback(stale);
  drawn->target = std::make_unique<RenderTarget>();
  drawn->target->createOffscreen(m_host.renderContext);
  drawn->target->setContentScale(contentScale);
  drawn->target->setLogicalSize(
      static_cast<std::uint32_t>(std::ceil(still.width)), static_cast<std::uint32_t>(std::ceil(still.height))
  );
  drawn->target->resize(
      static_cast<std::uint32_t>(std::ceil(still.width * contentScale)),
      static_cast<std::uint32_t>(std::ceil(still.height * contentScale))
  );
  widget->setAnimationManager(&drawn->animations);
  widget->create();
  widget->setContentScale(scale);
  drawn->root = ui::node({});
  drawn->root->setSize(still.width, still.height);
  Node* holder = drawn->root->addChild(ui::node({}));
  widget->update(drawn->target->renderer());
  widget->layout(drawn->target->renderer());
  holder->addChild(widget->releaseRoot());
  drawn->widget = std::move(widget);
  return drawn;
}

void WidgetGallery::render(Drawn& drawn) {
  drawn.stale = false;
  Still& still = drawn.still;
  DesktopWidget& widget = *drawn.widget;
  Renderer& renderer = drawn.target->renderer();
  widget.update(renderer);
  widget.layout(renderer);
  const float width = std::max(1.0F, widget.intrinsicWidth());
  const float height = std::max(1.0F, widget.intrinsicHeight());
  const float fit = std::min({1.0F, still.width / width, still.height / height});
  Node& holder = *drawn.root->children().front();
  holder.setFrameSize(width, height);
  holder.setPosition((still.width - width) * 0.5F, (still.height - height) * 0.5F);
  holder.setScale(fit);
  still.radius = 0.0F;
  if (widget.hasVisibleBackground()) {
    const DesktopWidget::BackgroundRect covered = widget.backgroundRect();
    still.body = {
        (still.width - width * fit) * 0.5F + covered.x * fit, (still.height - height * fit) * 0.5F + covered.y * fit,
        covered.width * fit, covered.height * fit
    };
    still.radius = widget.backgroundRadius() * fit;
  }
  // A still shows where things end up.
  drawn.animations.tick(10'000.0F);
  (void)m_host.renderContext.renderScene(*drawn.target, drawn.root.get());
  still.texture = m_host.renderContext.finishedOffscreenTexture(*drawn.target);
  ++still.revision;
}
