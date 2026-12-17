#include <vector>
// <- @keyword
//       ^^^^^^^^ @string
namespace app::detail {
// <- @keyword
//        ^^^ @module
//           ^^ @punctuation.delimiter
//             ^^^^^^ @module
template <typename T, int N = 3>
// <- @keyword
//       ^ @punctuation.bracket
//        ^^^^^^^^ @keyword
//                 ^ @type
//                    ^^^ @type.builtin
//                        ^ @variable.parameter !@variable
//                            ^ @number
//                             ^ @punctuation.bracket
requires std::integral<T>
// <- @keyword
//       ^^^ @module
//            ^^^^^^^^ @type
class Box : public Base {
// <- @keyword
//    ^^^ @type
//          ^^^^^^ @keyword
//                 ^^^^ @type
public:
// <- @keyword
  explicit Box(T v) noexcept : value_(v) {}
//^^^^^^^^ @keyword
//         ^^^ @function
//               ^ @variable.parameter
//                  ^^^^^^^^ @keyword
//                             ^^^^^^ @property
  virtual ~Box() override = default;
//^^^^^^^ @keyword
//         ^^^ @function
//               ^^^^^^^^ @keyword
//                          ^^^^^^^ @keyword
  T get() const { return this->value_; }
//  ^^^ @function.method
//        ^^^^^ @keyword
//                ^^^^^^ @keyword
//                       ^^^^ @variable.builtin
//                           ^^ @operator
//                             ^^^^^^ @property
  bool operator==(const Box &rhs) const;
//^^^^ @type.builtin
//     ^^^^^^^^ @keyword
//             ^^ @operator
//                           ^^^ @variable.parameter
  [[nodiscard]] static constexpr int size() { return N; }
//^^ @punctuation.bracket
//  ^^^^^^^^^ @attribute
//           ^^ @punctuation.bracket
//              ^^^^^^ @keyword
//                     ^^^^^^^^^ @keyword
//                                   ^^^^ @function.method
//                                                   ^ @constant
private:
// <- @keyword
  T value_;
//  ^^^^^^ @property
};
}
auto f = [](int a, auto &&...rest) -> int { return a and not 0; };
// <- @type
//              ^ @variable.parameter
//                        ^^^ @operator
//                           ^^^^ @variable.parameter
//                                                   ^^^ @operator
//                                                       ^^^ @operator
//                                                           ^ @number
void run() {
// <- @type.builtin
//   ^^^ @function
  std::vector<int> v;
//^^^ @module
//     ^^^^^^ @type
//            ^^^ @type.builtin
  v.push_back(1);
//  ^^^^^^^^^ @function.method
  auto p = nullptr;
//         ^^^^^^^ @constant.builtin
  auto s = R"x(raw)x";
//         ^^^^ @string
//             ^^^ @string
  int *q = new int(3);
//         ^^^ @keyword
  throw std::runtime_error("bad");
//^^^^^ @keyword
//           ^^^^^^^^^^^^^ @function
//                         ^^^^^ @string
  try { } catch (const std::exception &err) { }
//^^^ @keyword
//        ^^^^^ @keyword
//                          ^^^^^^^^^ @type
//                                     ^^^ @variable.parameter
  auto d = 1.5_km;
//         ^^^ @number
//            ^^^ @function
  int c = app::detail::Box<int>::size();
//        ^^^ @module
//             ^^^^^^ @module
//                     ^^^ @type
//                               ^^^^ @function
  auto m = std::make_unique<Box<int>>(2);
//              ^^^^^^^^^^^ @function
//                          ^^^ @type
}
int Box::get() { return 0; }
//  ^^^ @type
//       ^^^ @function
