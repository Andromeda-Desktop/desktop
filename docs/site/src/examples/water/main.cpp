#include "app/desk_app.h"
#include "ui/builders.h"

#include <format>

class Water final : public DeskApp {
public:
  Water() : DeskApp({.id = "org.example.Water", .name = "Water"}) {}

protected:
  AppWindow& createWindow() override {
    AppWindow& window = addWindow({.width = 420, .height = 320});
    window.setContentBuilder([this, &window](Renderer&, float, float) {
      const int glasses = state().get<int>("/glasses", 0);
      auto page = ui::column({
          .align = FlexAlign::Center,
          .justify = FlexJustify::Center,
          .gap = 16,
          .flexGrow = 1,
      });
      page->addChild(ui::label({
          .text = std::format("{} glasses", glasses),
          .fontSize = 22,
      }));
      page->addChild(ui::button({
          .text = "Drink one",
          .variant = ButtonVariant::Primary,
          .onClick = [this, &window, glasses] {
            state().set("/glasses", glasses + 1);
            window.requestRebuild();
          },
      }));
      return page;
    });
    return window;
  }
};

int main(int argc, char* argv[]) {
  Water app;
  return app.run(argc, argv);
}
