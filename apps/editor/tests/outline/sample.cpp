#include <vector>

struct Delta {};

int alpha() { return 1; }

static int
beta(int x)
{
  return x;
}

namespace space {
  template <typename T>
  T gamma(T value) {
    return value;
  }

  int prototype(int);

  class Widget {
  public:
    Widget();
    ~Widget();
    void draw() const;
    int& count();
    void (*callback)(int);
    int size() const { return 0; }
  private:
    int m_size = 0;
  };

  using Ids = std::vector<int>;
}

void space::Widget::draw() const {
  if (true) {
    auto lambda = [](int y) { return y; };
  }
}

enum class Mode { On, Off };
