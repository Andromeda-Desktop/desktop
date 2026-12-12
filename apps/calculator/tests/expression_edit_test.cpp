#include "expression_edit.h"

#include <cassert>
#include <string>

int main() {
  using namespace calculator_edit;

  assert(hexDigit("", 0, 'A') == "0xA");
  assert(hexDigit("1+", 2, 'A') == "0xA");
  assert(hexDigit("(", 1, 'F') == "0xF");
  assert(hexDigit("0xF", 3, 'A') == "A");
  assert(hexDigit("0xF+", 4, 'A') == "0xA");
  assert(hexDigit("10", 2, 'A') == "A");
  assert(hexDigit("1.5", 3, 'B') == "B");
  assert(hexDigit("x_1", 3, 'C') == "C");
  assert(hexDigit("0xF+12", 2, 'A') == "A");
  assert(hexDigit("0xF+12", 4, 'A') == "0xA");
  assert(hexDigit("12", 99, 'D') == "D");

  assert(negated("5") == "-(5)");
  assert(negated("-(5)") == "5");
  assert(negated("-(1+2)") == "1+2");
  assert(negated("-(1)+(2)") == "-(-(1)+(2))");
  assert(negated("-(1)") == "1");
  assert(negated("-(1)*(2)") == "-(-(1)*(2))");
  assert(negated("-((1)+(2))") == "(1)+(2)");
  assert(negated("-(") == "-(-()");
  assert(negated("(1)") == "-((1))");
  assert(negated("-3") == "-(-3)");
  return 0;
}
