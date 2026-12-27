#include "shell/settings/settings_hosted_page.h"

#include "shell/control_center/detail/detail_page.h"
#include "ui/style.h"

#include <algorithm>

namespace settings {
  namespace {

    class HostedPage final : public Flex {
    public:
      HostedPage(control_center::DetailPage& page, float scale) : m_page(page) {
        setDirection(FlexDirection::Vertical);
        setAlign(FlexAlign::Stretch);
        setGap(Tokens::spaceP12 * scale);
        page.setContentScale(scale);
        if (auto actions = page.createHeaderActions(); actions != nullptr) {
          actions->setJustify(FlexJustify::End);
          m_actions = actions.get();
          addChild(std::move(actions));
        }
        m_body = static_cast<Flex*>(addChild(page.create()));
      }

    protected:
      void doLayout(Renderer& renderer) override {
        if (width() > 0.0F) {
          setSizeFromLayout(width(), place(renderer, width()));
        }
      }

      LayoutSize doMeasure(Renderer& renderer, const LayoutConstraints& constraints) override {
        if (!constraints.hasMaxWidth) {
          return Flex::doMeasure(renderer, constraints);
        }
        return constraints.constrain(
            LayoutSize{.width = constraints.maxWidth, .height = place(renderer, constraints.maxWidth)}
        );
      }

      void doArrange(Renderer& renderer, const LayoutRect& rect) override {
        setPosition(rect.x, rect.y);
        setSizeFromLayout(rect.width, rect.height);
        place(renderer, rect.width);
      }

    private:
      float place(Renderer& renderer, float width) {
        float top = 0.0F;
        if (m_actions != nullptr) {
          LayoutConstraints constraints;
          constraints.setExactWidth(width);
          const float height = m_actions->measure(renderer, constraints).height;
          m_actions->arrange(renderer, {.x = 0.0F, .y = 0.0F, .width = width, .height = height});
          top = height + gap();
        }
        m_page.update(renderer);
        const float height = m_page.measureHeight(renderer, width);
        m_page.layout(renderer, width, height);
        m_body->setPosition(0.0F, top);
        return top + height;
      }

      control_center::DetailPage& m_page;
      Flex* m_actions = nullptr;
      Flex* m_body = nullptr;
    };

  } // namespace

  std::unique_ptr<Flex> hostedPage(control_center::DetailPage& page, float scale) {
    return std::make_unique<HostedPage>(page, scale);
  }

} // namespace settings
