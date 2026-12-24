#include "calculator/calc_engine.h"
#include "calculator/evaluation_locale.h"
#include "calculator/integer_expression.h"

#include <libqalculate/BuiltinFunctions.h>
#include <libqalculate/Calculator.h>
#include <libqalculate/Function.h>
#include <libqalculate/Unit.h>

#include <limits>
#include <memory>
#include <unordered_set>
#include <libqalculate/util.h>
#include <libxml/parser.h>
#include <libqalculate/MathStructure.h>

namespace {
  using namespace desk_calc;

  bool finiteValue(const MathStructure& value) {
    if (value.isNumber()) {
      return value.number().isReal() && !value.number().isInfinite();
    }
    if (value.isUnit()) {
      return true;
    }
    if (value.isAddition() || value.isMultiplication() || value.isPower()) {
      for (std::size_t i = 0; i < value.size(); ++i) {
        if (!finiteValue(value[i])) {
          return false;
        }
      }
      return true;
    }
    return value.isZero();
  }

  Unit* firstUnit(const MathStructure& value) {
    if (value.isUnit()) {
      return value.unit();
    }
    for (std::size_t i = 0; i < value.size(); ++i) {
      if (Unit* unit = firstUnit(value[i])) {
        return unit;
      }
    }
    return nullptr;
  }

  std::string conversionTarget(std::string_view expression) {
    const auto to = expression.rfind(" to ");
    if (to == std::string_view::npos) {
      return {};
    }
    auto target = expression.substr(to + 4);
    while (!target.empty() && std::isspace(static_cast<unsigned char>(target.back()))) {
      target.remove_suffix(1);
    }
    while (!target.empty() && std::isspace(static_cast<unsigned char>(target.front()))) {
      target.remove_prefix(1);
    }
    return std::string(target);
  }

  bool currencyCode(std::string_view target) {
    return target.size() == 3 && std::ranges::all_of(target, [](char c) { return c >= 'A' && c <= 'Z'; });
  }

  class QalculateEngine final : public desk_calc::Engine {
  public:
    QalculateEngine() {
      m_calc.loadExchangeRates();
      m_calc.loadGlobalDefinitions();
      m_calc.loadLocalDefinitions();
      if (auto* joule = m_calc.getUnit("J"); joule && !m_calc.getUnit("kWh")) {
        m_calc.addUnit(new AliasUnit("Energy", "kWh", "", "", "Kilowatt-hour", joule, "3600000", 1, "", false), false);
      }
      // Local definitions can reactivate built-ins; only disable these after all definitions are loaded.
      for (const int id : {FUNCTION_ID_COMMAND, FUNCTION_ID_PLOT, FUNCTION_ID_LOAD, FUNCTION_ID_EXPORT, FUNCTION_ID_SAVE}) {
        if (auto* function = m_calc.getFunctionById(id)) {
          function->setActive(false);
        }
      }
    }

    bool loadExchangeRates() override { return m_calc.loadExchangeRates(); }

    desk_calc::RateSources exchangeRateSources() override {
      desk_calc::RateSources sources;
      if (!m_calc.canFetch()) {
        return sources;
      }

      for (int i = 1;; ++i) {
        auto url = m_calc.getExchangeRatesUrl(i);
        auto file = m_calc.getExchangeRatesFileName(i);
        if (url.empty() || file.empty()) {
          return sources;
        }
        sources.emplace_back(std::move(url), std::move(file));
      }
    }

    desk_calc::Result evaluate(const desk_calc::Request& request, std::chrono::milliseconds budget) override {
      if (request.angle != Angle::LibraryDefault) {
        return evaluateApp(request, budget);
      }
      m_calc.clearMessages();
      EvaluationOptions eo = default_user_evaluation_options;
      eo.parse_options.dot_as_separator = m_calc.default_dot_as_separator;
      // This text is a search as often as a sum: "volume 40" is not v*o*l*u*m*e*40, so a word is one name or no sum.
      eo.parse_options.limit_implicit_multiplication = true;
      eo.parse_options.unknowns_enabled = false;
      PrintOptions po = default_print_options;
      po.use_unicode_signs = false;
      po.interval_display = INTERVAL_DISPLAY_SIGNIFICANT_DIGITS;
      Result result;
      result.normalizedExpression = m_calc.unlocalizeExpression(request.expression, eo.parse_options);
      if (result.normalizedExpression.empty()) {
        return result;
      }

      const auto start = std::chrono::steady_clock::now();
      result.value = m_calc.calculateAndPrint(result.normalizedExpression, static_cast<int>(budget.count()), eo, po);
      if (std::chrono::steady_clock::now() - start >= budget || m_calc.aborted()
          || result.value == m_calc.timedOutString()) {
        return {.status = Status::Timeout};
      }
      for (const auto* message = m_calc.message(); message != nullptr; message = m_calc.nextMessage()) {
        if (message->type() == MESSAGE_ERROR) {
          return result;
        }
      }
      if (!result.value.empty()) {
        result.status = Status::Success;
        result.display = result.value;
      }
      return result;
    }

  private:
    Result evaluateApp(const Request& request, std::chrono::milliseconds budget) {
      using Clock = std::chrono::steady_clock;
      const auto deadline = Clock::now() + budget;
      auto remaining = [&] {
        return static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count());
      };
      EvaluationLocale locale(request.locale);
      Result result;
      result.normalizedExpression = locale.unlocalize(request.expression);
      const auto last = result.normalizedExpression.find_last_not_of(" \t\n\r");
      if (last == std::string::npos || std::string_view("+-*/^(,&|~<>").contains(result.normalizedExpression[last])
          || std::string_view(result.normalizedExpression).substr(0, last + 1).ends_with(" to")
          || IntegerSyntax::endsInUnfinishedToken(result.normalizedExpression)) {
        result.status = Status::Incomplete;
        return result;
      }
      if (!request.commit && result.normalizedExpression.contains("rand")) {
        return {.status = Status::NeedsCommit};
      }
      const bool integer = request.integerContext || IntegerSyntax::usesIntegerSyntax(result.normalizedExpression);
      std::optional<IntegerExpression> lowered;
      if (integer) {
        lowered = IntegerSyntax(result.normalizedExpression, request).lower();
        if (!lowered) {
          return result;
        }
      }

      struct RestorePrecision {
        Calculator& calculator;
        int precision;
        ~RestorePrecision() { calculator.setPrecision(precision); }
      } restore{m_calc, m_calc.getPrecision()};
      m_calc.setPrecision(std::max(34, restore.precision));

      EvaluationOptions evaluation = default_user_evaluation_options;
      evaluation.allow_complex = false;
      evaluation.allow_infinite = false;
      evaluation.parse_options.angle_unit = request.angle == Angle::Degrees ? ANGLE_UNIT_DEGREES : ANGLE_UNIT_RADIANS;
      evaluation.parse_options.limit_implicit_multiplication = true;
      evaluation.mixed_units_conversion = MIXED_UNITS_CONVERSION_NONE;
      evaluation.auto_post_conversion = POST_CONVERSION_NONE;
      evaluation.parse_options.dot_as_separator = false;

      m_calc.clearMessages();
      m_calc.resetExchangeRatesUsed();
      MathStructure value;
      MathStructure target;
      MathStructure parsed;
      const int milliseconds = remaining();
      if (milliseconds <= 0) {
        return {.status = Status::Timeout};
      }
      m_calc.startControl(milliseconds);
      struct StopControl {
        Calculator& calculator;
        ~StopControl() { calculator.stopControl(); }
      };
      bool aborted = false;
      {
        const StopControl stop{m_calc};
        value = m_calc.calculate(lowered ? lowered->expression : result.normalizedExpression, evaluation, &parsed, &target);
        aborted = m_calc.aborted();
      }
      if (aborted || remaining() <= 0) {
        return {.status = Status::Timeout};
      }

      const std::string targetName = conversionTarget(result.normalizedExpression);
      auto* targetUnit = firstUnit(target);
      auto* sourceUnit = firstUnit(parsed);
      auto* outputUnit = firstUnit(value);
      if (!targetName.empty() && !targetUnit) {
        if (!currencyCode(targetName)) {
          return {.status = Status::IncompatibleUnits};
        }
        if (!isKnownCurrency(targetName)) {
          return {.status = Status::UnknownCurrency};
        }
        return {.status = sourceUnit && !sourceUnit->isCurrency() ? Status::IncompatibleUnits : Status::NoRates,
                .unit = targetName};
      }
      if (targetUnit && targetUnit->isCurrency() && !sourceUnit) {
        const auto separator = result.normalizedExpression.rfind(" to ");
        const auto preceding = std::string_view(result.normalizedExpression).substr(0, separator);
        const auto space = preceding.find_last_of(" \t");
        if (space != std::string_view::npos) {
          const std::string sourceName(preceding.substr(space + 1));
          if (currencyCode(sourceName)) {
            return {.status = isKnownCurrency(sourceName) ? Status::NoRates : Status::UnknownCurrency,
                    .unit = targetName};
          }
        }
      }
      if (sourceUnit && targetUnit && sourceUnit->isCurrency() != targetUnit->isCurrency()) {
        return {.status = Status::IncompatibleUnits};
      }
      if (targetUnit && outputUnit && !targetUnit->isCurrency()
          && targetUnit->baseUnit() != outputUnit->baseUnit()) {
        return {.status = Status::IncompatibleUnits};
      }
      for (const auto* message = m_calc.message(); message != nullptr; message = m_calc.nextMessage()) {
        if (message->type() == MESSAGE_ERROR) {
          return result;
        }
      }
      if ((!value.isNumber() && !outputUnit) || !finiteValue(value)) {
        if (value.isPower() && value.size() == 2 && value[0].isNumber() && value[1].isNumber()
            && value[0].number() > 1 && value[1].number() > 1000000) {
          result.status = Status::Timeout;
        }
        return result;
      }

      PrintOptions canonical = default_print_options;
      canonical.use_unicode_signs = UNICODE_SIGNS_OFF;
      canonical.interval_display = INTERVAL_DISPLAY_SIGNIFICANT_DIGITS;
      canonical.decimalpoint_sign = ".";
      canonical.comma_sign = ",";
      canonical.use_unit_prefixes = false;
      canonical.min_exp = EXP_NONE;
      if (lowered) {
        if (!value.isNumber() || !value.number().isInteger()) {
          return result;
        }
        const Number modulus = Number(2) ^ Number(request.wordSize);
        Number bits = value.number();
        if (!bits.mod(modulus)) {
          return result;
        }
        const auto half = modulus / 2;
        const Number interpreted = request.signedWord && bits >= half ? bits - modulus : bits;
        result.overflow = interpreted != value.number();
        result.value = interpreted.print(canonical);
        result.display = result.value;
        result.bases.push_back(result.value);
        for (const int base : {16, 8, 2}) {
          auto format = canonical;
          format.base = base;
          result.bases.push_back(bits.print(format));
        }
        result.unit = std::to_string(lowered->radix);
        result.status = Status::Success;
        return result;
      }

      if (targetUnit && targetUnit->isCurrency() && sourceUnit && sourceUnit != targetUnit) {
        auto rateDate = [&](const Unit& unit) -> std::int64_t {
          if (unit.referenceName() == "EUR") {
            return std::numeric_limits<std::int64_t>::max();
          }
          const int left = remaining();
          if (left <= 0) {
            return 0;
          }
          m_calc.resetExchangeRatesUsed();
          m_calc.startControl(left);
          int used = 0;
          {
            const StopControl stop{m_calc};
            (void)m_calc.calculate("1 " + unit.referenceName() + " to EUR", evaluation);
            used = m_calc.exchangeRatesUsed();
          }
          if (used == 5) {
            return std::min(m_calc.getExchangeRatesTime(3), m_calc.getExchangeRatesTime(4));
          }
          return used == 0 ? 0 : m_calc.getExchangeRatesTime(used);
        };
        result.rateDate = std::min(rateDate(*sourceUnit), rateDate(*targetUnit));
        if (result.rateDate <= 0) {
          return {.status = Status::NoRates, .unit = targetName};
        }
      }
      if (targetUnit || outputUnit) {
        result.unit = targetName.empty() ? (outputUnit ? outputUnit->referenceName() : targetUnit->referenceName()) : targetName;
      }
      if (const int left = remaining(); left > 0) {
        result.value = m_calc.print(value, left, canonical);
      }
      if (m_calc.aborted() || remaining() <= 0) {
        return {.status = Status::Timeout};
      }

      auto human = canonical;
      human.use_unicode_signs = outputUnit ? UNICODE_SIGNS_ON : UNICODE_SIGNS_OFF;
      human.decimalpoint_sign = locale.decimal();
      human.comma_sign = locale.decimal() == "." ? "," : ";";
      human.min_exp = 15;
      human.use_max_decimals = true;
      human.max_decimals = result.unit.empty() ? 15 : result.unit == "°C" || result.unit == "°F" ? 4 : 5;
      result.display = m_calc.print(value, remaining(), human);
      if (m_calc.aborted() || remaining() <= 0) {
        return {.status = Status::Timeout};
      }
      result.status = result.display.empty() || result.value.empty() ? Status::Invalid : Status::Success;
      return result;
    }

    bool isKnownCurrency(const std::string& name) {
      if (const auto* unit = m_calc.getUnit(name); unit && unit->isCurrency()) {
        return true;
      }
      if (!m_currencyCatalog) {
        m_currencyCatalog.emplace();
        const auto path = getGlobalDefinitionsDir() + "/currencies.xml";
        std::unique_ptr<xmlDoc, decltype(&xmlFreeDoc)> document(xmlReadFile(
            path.c_str(), nullptr, XML_PARSE_NONET | XML_PARSE_NOERROR | XML_PARSE_NOWARNING), xmlFreeDoc);
        if (document) {
          auto scan = [&](auto&& self, const xmlNode* nodes) -> void {
            for (auto* node = nodes; node; node = node->next) {
              if (xmlStrEqual(node->name, BAD_CAST "builtin_unit")) {
                if (xmlChar* id = xmlGetProp(node, BAD_CAST "name")) {
                  m_currencyCatalog->emplace(reinterpret_cast<const char*>(id));
                  xmlFree(id);
                }
              }
              self(self, node->children);
            }
          };
          scan(scan, xmlDocGetRootElement(document.get()));
        }
      }
      return m_currencyCatalog->contains(name);
    }

    Calculator m_calc;
    std::optional<std::unordered_set<std::string>> m_currencyCatalog;
  };
} // namespace

extern "C" __attribute__((visibility("default"))) desk_calc::Engine* noctalia_calc_engine_create_v2() {
  return new QalculateEngine();
}
