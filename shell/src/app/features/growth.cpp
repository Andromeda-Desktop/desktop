// The closed features tests/growth.sh measures, counted and typed by ANDROMEDA_GROWTH_COUNT and ANDROMEDA_GROWTH_KIND.
// Only a -Dgrowth_test build has them.
#include "app/shell_feature.h"
#include "app/shell_services.h"
#include "config/config_service.h"
#include "net/offline_settings.h"
#include "core/timer_manager.h"
#include "shell/panel/panel.h"
#include "shell/panel/panel_manager.h"
#include "ui/builders.h"
#include "ui/style.h"
#include "util/bounded_cache.h"

#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

  constexpr int kRows = 10;
  constexpr int kImages = 16;
  constexpr std::size_t kImageBytes = 256U * 1024U;

  class GrowthPanel : public Panel {
  public:
    void create() override {
      const float scale = contentScale();
      auto column = ui::column({.out = &m_column, .align = FlexAlign::Stretch, .gap = Style::spaceSm * scale});
      column->addChild(ui::label({.text = "Growth", .fontSize = Style::fontSizeTitle * scale}));
      for (int row = 0; row < kRows; ++row) {
        column->addChild(ui::label({.text = std::format("Row {}", row + 1), .fontSize = Style::fontSizeBody * scale}));
      }
      setRoot(std::move(column));
      if (m_animations != nullptr) {
        root()->setAnimationManager(m_animations);
      }
    }

    void onClose() override {
      m_column = nullptr;
      clearReleasedRoot();
    }

    [[nodiscard]] float preferredWidth() const override { return scaled(360.0F); }
    [[nodiscard]] float preferredHeight() const override { return scaled(420.0F); }

  protected:
    void doLayout(Renderer& renderer, float width, float height) override {
      if (m_column == nullptr) {
        return;
      }
      m_column->setSize(width, height);
      m_column->layout(renderer);
    }

    Flex* m_column = nullptr;
  };

  class FullGrowthPanel : public GrowthPanel {
  public:
    explicit FullGrowthPanel(const ConfigService& config) : m_config(config) {}

    void create() override {
      GrowthPanel::create();
      m_column->addChild(ui::label({.out = &m_value, .fontSize = Style::fontSizeBody * contentScale()}));
      showValue();
    }

    void onOpen(std::string_view context) override {
      (void)context;
      for (int image = 0; image < kImages; ++image) {
        m_images.put(image, std::vector<std::uint8_t>(kImageBytes, static_cast<std::uint8_t>(image + 1)));
      }
      m_timer.startRepeating(std::chrono::seconds(1), [this] {
        ++m_seconds;
        PanelManager::instance().requestUpdateOnly();
      });
    }

    void onClose() override {
      m_timer.stop();
      m_images.clear();
      m_value = nullptr;
      GrowthPanel::onClose();
    }

  private:
    void doUpdate(Renderer& renderer) override {
      (void)renderer;
      showValue();
    }

    void showValue() {
      if (m_value != nullptr) {
        m_value->setText(std::format("Offline {}, open for {} s", offlineMode(m_config.config()), m_seconds));
      }
    }

    const ConfigService& m_config;
    BoundedCache<int, std::vector<std::uint8_t>> m_images{
        "growth.images", {.bytes = kImages * kImageBytes}, [](const std::vector<std::uint8_t>& image) { return image.size(); }
    };
    Timer m_timer;
    Label* m_value = nullptr;
    int m_seconds = 0;
  };

  int growthCount() {
    const char* value = std::getenv("ANDROMEDA_GROWTH_COUNT");
    if (value == nullptr) {
      return 0;
    }
    const std::string_view text(value);
    int count = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), count);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || count < 0) {
      throw std::runtime_error(std::format("ANDROMEDA_GROWTH_COUNT is not a count: '{}'", text));
    }
    return count;
  }

  class GrowthFeature final : public shell_features::Feature {
  public:
    explicit GrowthFeature(ConfigService& config) : m_config(config) {}

    void registerPanels(PanelManager& panels) override {
      const int count = growthCount();
      if (count == 0) {
        return;
      }
      const char* value = std::getenv("ANDROMEDA_GROWTH_KIND");
      const std::string_view kind = value != nullptr ? value : "";
      if (kind != "empty" && kind != "full") {
        throw std::runtime_error(std::format("ANDROMEDA_GROWTH_KIND must be empty or full, not '{}'", kind));
      }
      for (int n = 0; n < count; ++n) {
        const std::string id = std::format("growth-{}", n);
        if (kind == "full") {
          panels.registerPanel(id, [this] { return std::make_unique<FullGrowthPanel>(m_config); });
        } else {
          panels.registerPanel(id, [] { return std::make_unique<GrowthPanel>(); });
        }
      }
    }

  private:
    ConfigService& m_config;
  };

} // namespace

namespace shell_features {

  std::unique_ptr<shell_features::Feature> growth(ShellServices& services) {
    return std::make_unique<GrowthFeature>(services.get<ConfigService>());
  }

} // namespace shell_features
