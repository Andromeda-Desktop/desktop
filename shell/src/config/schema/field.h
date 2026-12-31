#pragma once

#include "config/color_spec.h"
#include "config/enum_option.h"
#include "config/schema/diagnostics.h"
#include "protocols/toml.h"
#include "util/file_utils.h"
#include "util/string_utils.h"

#include <cmath>
#include <cstdint>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace andromeda::config::schema {

  // Optional numeric constraint carried by a Field. Single source for parse-time
  // clamping, GUI slider bounds, and range validation. Either bound may be
  // omitted (e.g. a min-only floor); `step` is GUI metadata only.
  template <typename T> struct Range {
    std::optional<T> min = std::nullopt;
    std::optional<T> max = std::nullopt;
    std::optional<T> step = std::nullopt;
  };

  template <typename T> T applyRange(T value, const Range<T>& range) {
    if (range.min && value < *range.min) {
      value = *range.min;
    }
    if (range.max && value > *range.max) {
      value = *range.max;
    }
    return value;
  }

  // Mirror of ConfigService's finiteDouble: accept a double or an int, reject
  // non-finite. Keeps float/double reads behaviorally identical to the old code.
  inline std::optional<double> finiteDouble(const toml::node_view<const toml::node>& node) {
    if (auto v = node.value<double>()) {
      if (!std::isfinite(*v)) {
        return std::nullopt;
      }
      return v;
    }
    if (auto v = node.value<std::int64_t>()) {
      return static_cast<double>(*v);
    }
    return std::nullopt;
  }

  inline std::string_view tomlTypeName(const toml::node& node) {
    switch (node.type()) {
    case toml::node_type::string:
      return "a string";
    case toml::node_type::integer:
      return "an integer";
    case toml::node_type::floating_point:
      return "a number";
    case toml::node_type::boolean:
      return "a boolean";
    case toml::node_type::date:
    case toml::node_type::time:
    case toml::node_type::date_time:
      return "a date/time";
    case toml::node_type::array:
      return "an array";
    case toml::node_type::table:
      return "a table";
    case toml::node_type::none:
      break;
    }
    return "an unknown value";
  }

  // Reports a value of the wrong type at `path`. The field keeps its default (or drops the entry),
  // which used to happen silently.
  inline void warnWrongType(Diagnostics& diag, std::string path, const toml::node& node, std::string_view expected) {
    diag.warn(std::move(path), "expected " + std::string(expected) + ", found " + std::string(tomlTypeName(node)));
  }

  // Same, for a key of `tbl` that is present but was not read.
  inline void warnWrongType(
      const toml::table& tbl, std::string_view key, std::string_view parentPath, Diagnostics& diag,
      std::string_view expected
  ) {
    if (const toml::node* node = tbl.get(key); node != nullptr) {
      warnWrongType(diag, joinPath(parentPath, key), *node, expected);
    }
  }

  // A non-finite float is the right type but unusable; report it apart from wrong types.
  inline void
  warnUnusableNumber(const toml::table& tbl, std::string_view key, std::string_view parentPath, Diagnostics& diag) {
    const toml::node* node = tbl.get(key);
    if (node == nullptr) {
      return;
    }
    if (node->is_floating_point()) {
      diag.warn(joinPath(parentPath, key), "expected a finite number");
      return;
    }
    warnWrongType(diag, joinPath(parentPath, key), *node, "a number");
  }

  // String list entries: non-strings are dropped with a warning at `path[index]`.
  inline std::vector<std::string> readStringArray(const toml::array& arr, std::string_view path, Diagnostics& diag) {
    std::vector<std::string> values;
    std::size_t index = 0;
    for (const auto& item : arr) {
      if (auto s = item.value<std::string>()) {
        values.push_back(*s);
      } else {
        warnWrongType(diag, std::string(path) + '[' + std::to_string(index) + ']', item, "a string");
      }
      ++index;
    }
    return values;
  }

  // Free-form string map entries: non-strings are dropped with a warning at `path.key`.
  inline std::unordered_map<std::string, std::string>
  readStringMap(const toml::table& sub, std::string_view path, Diagnostics& diag) {
    std::unordered_map<std::string, std::string> values;
    for (const auto& [entryKey, node] : sub) {
      if (auto value = node.value<std::string>()) {
        values.emplace(std::string(entryKey.str()), std::move(*value));
      } else {
        warnWrongType(diag, joinPath(path, entryKey.str()), node, "a string");
      }
    }
    return values;
  }

  // The settings window row of a field; the settings registry builds rows only for fields that have one.
  // The field factory fills `range` and `choices` from its own range and enum table. A `range` set in the
  // RowSpec wins: some controls offer a narrower range than the config accepts.
  struct RowSpec {
    enum class Kind : std::uint8_t { Toggle, Slider, Select, Text, Stepper, Color, OptionalStepper, List };
    enum class Options : std::uint8_t { None, Outputs, Fonts, BatteryDevices, Languages, SoundThemes, ClockStyles };
    enum class Browse : std::uint8_t { None, Folder, File };
    enum class Needs : std::uint8_t { None, Ddcutil, SystemdUser, GammaControl, Face, Fingerprint, LightSensor, PresenceSensor };
    struct Choice {
      std::string_view value;
      std::string_view labelKey;
    };

    Kind kind = Kind::Toggle;
    std::string_view section; // settings page id, e.g. "control-center"
    std::string_view group;
    // Translation id between "settings.schema." and ".label"/".description". Empty = "<section>.<key>",
    // with '_' in the key written as '-'.
    std::string_view label;
    std::string_view title; // title translation id when it differs from `label`, e.g. "shared.enabled"
    std::string_view tags;  // extra search words
    bool segmented = false;  // select shown as a pill group
    bool integer = false;    // slider value written as an integer
    std::string_view suffix; // slider or stepper value suffix, e.g. "px"
    // Text placeholder: a translation key, or literal text when placeholderKey is empty.
    std::string_view placeholderKey;
    std::string_view placeholder;
    float width = 0.0F; // text field or select width; 0 = default
    Browse browse = Browse::None;
    Range<double> range;
    std::vector<Choice> choices;
    Options options = Options::None; // list suggestions or select options resolved by the settings registry
    bool clearOnEmpty = false;       // select: choosing the empty value removes the key
    bool allowNone = false;          // colour offers an unset entry
    std::string_view unsetLabelKey;  // label of the unset colour or stepper state
    int fallback = 0;                // optional stepper value when it leaves the unset state
    // A toggle whose system feature is missing can only be switched off, and its description
    // becomes "settings.schema.<label>.<missingKey>".
    Needs needs = Needs::None;
    std::string_view missingKey;
    Needs hideWithout = Needs::None;  // a sensor whose absence hides the row
  };

  // One descriptor: binds a single TOML key in a parent table to part of a
  // Struct. read() pulls the key into `out`; write() emits it from `in`. Both
  // are no-ops when the key is absent (read) — leaving the struct default.
  template <typename Struct> struct Field {
    std::string_view key;
    std::function<void(const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics& diag)> read;
    std::function<void(toml::table& tbl, const Struct& in)> write;
    // Set only for composite fields (sub-tables/named-maps/arrays): recurse into
    // this key and append dotted paths of unrecognized child keys. Null for leaves.
    std::function<void(const toml::table& tbl, std::string_view parentPath, std::vector<std::string>& unknown)>
        findUnknown = nullptr;
    std::optional<RowSpec> row = std::nullopt;
    // Set only for composite fields: append the path of every setting under this key.
    std::function<void(std::string_view parentPath, std::vector<std::string>& paths)> listChildren = nullptr;
    bool retired = false; // read and dropped, never written
  };

  // Ordered set of fields for one struct. Insertion order is the serialization
  // order — keep it identical to the config_export::serialize emission order.
  template <typename Struct> using Schema = std::vector<Field<Struct>>;

  // ── Leaf codec factories ─────────────────────────────────────────────────

  template <typename Struct>
  Field<Struct> field(bool Struct::* member, std::string_view key, std::optional<RowSpec> row = std::nullopt) {
    return Field<Struct>{
        key,
        [member, key](const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics& diag) {
          if (auto v = tbl[key].value<bool>()) {
            out.*member = *v;
          } else {
            warnWrongType(tbl, key, parentPath, diag, "a boolean");
          }
        },
        [member, key](toml::table& tbl, const Struct& in) { tbl.insert_or_assign(key, in.*member); },
        nullptr,
        std::move(row),
    };
  }

  template <typename Struct>
  Field<Struct> field(std::string Struct::* member, std::string_view key, std::optional<RowSpec> row = std::nullopt) {
    return Field<Struct>{
        key,
        [member, key](const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics& diag) {
          if (auto v = tbl[key].value<std::string>()) {
            out.*member = *v;
          } else {
            warnWrongType(tbl, key, parentPath, diag, "a string");
          }
        },
        [member, key](toml::table& tbl, const Struct& in) { tbl.insert_or_assign(key, in.*member); },
        nullptr,
        std::move(row),
    };
  }

  template <typename Struct>
  Field<Struct> field(
      std::int32_t Struct::* member, std::string_view key, std::optional<Range<std::int64_t>> range = std::nullopt,
      std::optional<RowSpec> row = std::nullopt
  ) {
    if (row && range && !row->range.min) {
      row->range = {range->min, range->max, range->step};
    }
    if (row) {
      row->integer = true;
    }
    return Field<Struct>{
        key,
        [member, key, range](const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics& diag) {
          if (auto v = tbl[key].value<std::int64_t>()) {
            std::int64_t value = *v;
            if (range) {
              value = applyRange(value, *range);
            }
            out.*member = static_cast<std::int32_t>(value);
          } else {
            warnWrongType(tbl, key, parentPath, diag, "an integer");
          }
        },
        [member, key](toml::table& tbl, const Struct& in) {
          tbl.insert_or_assign(key, static_cast<std::int64_t>(in.*member));
        },
        nullptr,
        std::move(row),
    };
  }

  template <typename Struct>
  Field<Struct> field(
      float Struct::* member, std::string_view key, std::optional<Range<float>> range = std::nullopt,
      std::optional<RowSpec> row = std::nullopt
  ) {
    if (row && range && !row->range.min) {
      row->range = {range->min, range->max, range->step};
    }
    return Field<Struct>{
        key,
        [member, key, range](const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics& diag) {
          if (auto v = finiteDouble(tbl[key])) {
            auto value = static_cast<float>(*v);
            if (range) {
              value = applyRange(value, *range);
            }
            out.*member = value;
          } else {
            warnUnusableNumber(tbl, key, parentPath, diag);
          }
        },
        [member, key](toml::table& tbl, const Struct& in) {
          tbl.insert_or_assign(key, static_cast<double>(in.*member));
        },
        nullptr,
        std::move(row),
    };
  }

  template <typename Struct>
  Field<Struct>
  field(double Struct::* member, std::string_view key, std::optional<Range<double>> range = std::nullopt) {
    return Field<Struct>{
        key,
        [member, key, range](const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics& diag) {
          if (auto v = finiteDouble(tbl[key])) {
            double value = *v;
            if (range) {
              value = applyRange(value, *range);
            }
            out.*member = value;
          } else {
            warnUnusableNumber(tbl, key, parentPath, diag);
          }
        },
        [member, key](toml::table& tbl, const Struct& in) { tbl.insert_or_assign(key, in.*member); },
    };
  }

  // Optional scalar written only when set (mirrors `if (x.has_value()) emit`).
  // Read accepts an int or finite double, matching finiteDouble.
  template <typename Struct> Field<Struct> field(std::optional<double> Struct::* member, std::string_view key) {
    return Field<Struct>{
        key,
        [member, key](const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics& diag) {
          if (auto v = finiteDouble(tbl[key])) {
            out.*member = v;
          } else {
            warnUnusableNumber(tbl, key, parentPath, diag);
          }
        },
        [member, key](toml::table& tbl, const Struct& in) {
          if ((in.*member).has_value()) {
            tbl.insert_or_assign(key, *(in.*member));
          }
        },
    };
  }

  template <typename Struct> Field<Struct> field(std::optional<std::int32_t> Struct::* member, std::string_view key) {
    return Field<Struct>{
        key,
        [member, key](const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics& diag) {
          if (auto v = tbl[key].value<std::int64_t>()) {
            out.*member = static_cast<std::int32_t>(*v);
          } else {
            warnWrongType(tbl, key, parentPath, diag, "an integer");
          }
        },
        [member, key](toml::table& tbl, const Struct& in) {
          if ((in.*member).has_value()) {
            tbl.insert_or_assign(key, static_cast<std::int64_t>(*(in.*member)));
          }
        },
    };
  }

  template <typename Struct> Field<Struct> field(std::optional<std::string> Struct::* member, std::string_view key) {
    return Field<Struct>{
        key,
        [member, key](const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics& diag) {
          if (auto v = tbl[key].value<std::string>()) {
            out.*member = *v;
          } else {
            warnWrongType(tbl, key, parentPath, diag, "a string");
          }
        },
        [member, key](toml::table& tbl, const Struct& in) {
          if ((in.*member).has_value()) {
            tbl.insert_or_assign(key, *(in.*member));
          }
        }
    };
  }

  template <typename Struct>
  Field<Struct>
  field(std::vector<std::string> Struct::* member, std::string_view key, std::optional<RowSpec> row = std::nullopt) {
    return Field<Struct>{
        key,
        [member, key](const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics& diag) {
          if (const auto* arr = tbl[key].as_array()) {
            out.*member = readStringArray(*arr, joinPath(parentPath, key), diag);
          } else {
            warnWrongType(tbl, key, parentPath, diag, "an array of strings");
          }
        },
        [member, key](toml::table& tbl, const Struct& in) {
          toml::array arr;
          for (const auto& value : in.*member) {
            arr.push_back(value);
          }
          tbl.insert_or_assign(key, std::move(arr));
        },
        nullptr,
        std::move(row),
    };
  }

  // A sub-table of free-form string keys to string values (e.g. `[bar.<name>.actions]`). Keys are
  // not part of the schema, so no unknown-key detection applies; the consumer validates them.
  template <typename Struct>
  Field<Struct> field(std::unordered_map<std::string, std::string> Struct::* member, std::string_view key) {
    return Field<Struct>{
        key,
        [member, key](const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics& diag) {
          const auto* sub = tbl[key].as_table();
          if (sub == nullptr) {
            warnWrongType(tbl, key, parentPath, diag, "a table of strings");
            return;
          }
          out.*member = readStringMap(*sub, joinPath(parentPath, key), diag);
        },
        [member, key](toml::table& tbl, const Struct& in) {
          // Omitted entirely when unset, so an untouched config gains no empty table.
          if ((in.*member).empty()) {
            return;
          }
          toml::table sub;
          for (const auto& [entryKey, value] : in.*member) {
            sub.insert_or_assign(entryKey, value);
          }
          tbl.insert_or_assign(key, std::move(sub));
        },
    };
  }

  // The same sub-table as a monitor override: absent means "inherit", present replaces the bar's
  // whole table rather than merging key by key.
  template <typename Struct>
  Field<Struct>
  field(std::optional<std::unordered_map<std::string, std::string>> Struct::* member, std::string_view key) {
    return Field<Struct>{
        key,
        [member, key](const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics& diag) {
          const auto* sub = tbl[key].as_table();
          if (sub == nullptr) {
            warnWrongType(tbl, key, parentPath, diag, "a table of strings");
            return;
          }
          out.*member = readStringMap(*sub, joinPath(parentPath, key), diag);
        },
        [member, key](toml::table& tbl, const Struct& in) {
          if (!(in.*member).has_value()) {
            return;
          }
          toml::table sub;
          for (const auto& [entryKey, value] : *(in.*member)) {
            sub.insert_or_assign(entryKey, value);
          }
          tbl.insert_or_assign(key, std::move(sub));
        },
    };
  }

  // Escape hatch for a single key whose read/write don't fit a stock codec
  // (e.g. a value that cascades to sibling fields, or bespoke validation).
  template <typename Struct>
  Field<Struct> custom(
      std::string_view key,
      std::function<void(const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics& diag)> read,
      std::function<void(toml::table& tbl, const Struct& in)> write, std::optional<RowSpec> row = std::nullopt
  ) {
    return Field<Struct>{key, std::move(read), std::move(write), nullptr, std::move(row)};
  }

  // Plain string, but emitted only when non-empty (shell.lang).
  template <typename Struct>
  Field<Struct>
  stringIfNonEmptyField(std::string Struct::* member, std::string_view key, std::optional<RowSpec> row = std::nullopt) {
    return custom<Struct>(
        key,
        [member, key](const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics& diag) {
          if (auto v = tbl[key].value<std::string>()) {
            out.*member = *v;
          } else {
            warnWrongType(tbl, key, parentPath, diag, "a string");
          }
        },
        [member, key](toml::table& tbl, const Struct& in) {
          if (!(in.*member).empty()) {
            tbl.insert_or_assign(key, in.*member);
          }
        },
        std::move(row)
    );
  }

  template <typename Struct>
  Field<Struct> optionalBoolField(std::optional<bool> Struct::* member, std::string_view key) {
    return custom<Struct>(
        key,
        [member, key](const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics& diag) {
          if (auto v = tbl[key].value<bool>()) {
            out.*member = v;
          } else {
            warnWrongType(tbl, key, parentPath, diag, "a boolean");
          }
        },
        [member, key](toml::table& tbl, const Struct& in) {
          if ((in.*member).has_value()) {
            tbl.insert_or_assign(key, *(in.*member));
          }
        }
    );
  }

  template <typename Struct>
  Field<Struct>
  optionalStringVectorField(std::optional<std::vector<std::string>> Struct::* member, std::string_view key) {
    return custom<Struct>(
        key,
        [member, key](const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics& diag) {
          if (const auto* arr = tbl[key].as_array()) {
            out.*member = readStringArray(*arr, joinPath(parentPath, key), diag);
          } else {
            warnWrongType(tbl, key, parentPath, diag, "an array of strings");
          }
        },
        [member, key](toml::table& tbl, const Struct& in) {
          if ((in.*member).has_value()) {
            toml::array arr;
            for (const auto& v : *(in.*member)) {
              arr.push_back(v);
            }
            tbl.insert_or_assign(key, std::move(arr));
          }
        }
    );
  }

  template <typename Struct>
  Field<Struct> optionalIntField(
      std::optional<std::int32_t> Struct::* member, std::string_view key,
      std::optional<Range<std::int64_t>> range = std::nullopt
  ) {
    return custom<Struct>(
        key,
        [member, key, range](const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics& diag) {
          if (auto v = tbl[key].value<std::int64_t>()) {
            const std::int64_t value = range ? applyRange(*v, *range) : *v;
            out.*member = static_cast<std::int32_t>(value);
          } else {
            warnWrongType(tbl, key, parentPath, diag, "an integer");
          }
        },
        [member, key](toml::table& tbl, const Struct& in) {
          if ((in.*member).has_value()) {
            tbl.insert_or_assign(key, static_cast<std::int64_t>(*(in.*member)));
          }
        }
    );
  }

  template <typename Struct>
  Field<Struct> optionalFloatField(
      std::optional<float> Struct::* member, std::string_view key, std::optional<Range<float>> range = std::nullopt
  ) {
    return custom<Struct>(
        key,
        [member, key, range](const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics& diag) {
          if (auto v = finiteDouble(tbl[key])) {
            auto value = static_cast<float>(*v);
            if (range) {
              value = applyRange(value, *range);
            }
            out.*member = value;
          } else {
            warnUnusableNumber(tbl, key, parentPath, diag);
          }
        },
        [member, key](toml::table& tbl, const Struct& in) {
          if ((in.*member).has_value()) {
            tbl.insert_or_assign(key, static_cast<double>(*(in.*member)));
          }
        }
    );
  }

  // A key removed from the schema: read and dropped, never written, so old files load without an unknown-key warning.
  template <typename Struct> Field<Struct> retiredField(std::string_view key) {
    auto result = custom<Struct>(
        key, [](const toml::table&, Struct&, std::string_view, Diagnostics&) {}, [](toml::table&, const Struct&) {}
    );
    result.retired = true;
    return result;
  }

  // String holding a filesystem path: ~ and $VARS expand on read, emitted raw.
  template <typename Struct>
  Field<Struct>
  pathStringField(std::string Struct::* member, std::string_view key, std::optional<RowSpec> row = std::nullopt) {
    auto result = custom<Struct>(
        key,
        [member, key](const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics& diag) {
          if (auto v = tbl[key].value<std::string>()) {
            out.*member = v->empty() ? *v : FileUtils::expandUserPath(FileUtils::expandEnvVars(*v)).string();
          } else {
            warnWrongType(tbl, key, parentPath, diag, "a string");
          }
        },
        [member, key](toml::table& tbl, const Struct& in) { tbl.insert_or_assign(key, in.*member); }
    );
    result.row = std::move(row);
    return result;
  }

  template <typename Struct>
  Field<Struct> optionalPathStringField(std::optional<std::string> Struct::* member, std::string_view key) {
    return custom<Struct>(
        key,
        [member, key](const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics& diag) {
          if (auto v = tbl[key].value<std::string>()) {
            out.*member = v->empty() ? *v : FileUtils::expandUserPath(FileUtils::expandEnvVars(*v)).string();
          } else {
            warnWrongType(tbl, key, parentPath, diag, "a string");
          }
        },
        [member, key](toml::table& tbl, const Struct& in) {
          if ((in.*member).has_value()) {
            tbl.insert_or_assign(key, *(in.*member));
          }
        }
    );
  }

  // optional<ColorSpec> stored as a config string. alwaysEmit writes string-or-empty unconditionally, otherwise only
  // when set. A present non-string value is a hard error.
  template <typename Struct>
  Field<Struct> colorSpecField(
      std::optional<ColorSpec> Struct::* member, std::string_view key, bool alwaysEmit,
      std::optional<RowSpec> row = std::nullopt
  ) {
    return custom<Struct>(
        key,
        [member, key](const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics&) {
          if (!tbl.contains(key)) {
            return;
          }
          auto v = tbl[key].value<std::string>();
          if (!v) {
            throw std::runtime_error(joinPath(parentPath, key) + ": expected string ColorSpec");
          }
          if (StringUtils::trim(*v).empty()) {
            out.*member = std::nullopt;
          } else {
            out.*member = colorSpecFromConfigString(*v, joinPath(parentPath, key));
          }
        },
        [member, key, alwaysEmit](toml::table& tbl, const Struct& in) {
          if ((in.*member).has_value()) {
            tbl.insert_or_assign(key, colorSpecToConfigString(*(in.*member)));
          } else if (alwaysEmit) {
            tbl.insert_or_assign(key, std::string{});
          }
        },
        std::move(row)
    );
  }

  // A keyless field that runs cross-field logic after all leaf reads (enforcing
  // invariants a per-field codec can't express, e.g. day > night). Writes
  // nothing. Place it last in a Schema so it sees the fully-read struct.
  template <typename Struct>
  Field<Struct> finalize(std::function<void(Struct& out, std::string_view parentPath, Diagnostics& diag)> fn) {
    return Field<Struct>{
        "",
        [fn = std::move(fn)](const toml::table&, Struct& out, std::string_view parentPath, Diagnostics& diag) {
          fn(out, parentPath, diag);
        },
        [](toml::table&, const Struct&) {},
    };
  }

  // Pointer+count views over an EnumOption<E>[] table, so codecs can capture a
  // stable pointer (the tables are static constexpr) instead of an array ref.
  template <typename Enum>
  std::optional<Enum> enumLookup(const EnumOption<Enum>* opts, std::size_t n, std::string_view key) {
    for (std::size_t i = 0; i < n; ++i) {
      if (opts[i].key == key) {
        return opts[i].value;
      }
    }
    return std::nullopt;
  }

  template <typename Enum> std::string_view enumKeyOf(const EnumOption<Enum>* opts, std::size_t n, Enum value) {
    for (std::size_t i = 0; i < n; ++i) {
      if (opts[i].value == value) {
        return opts[i].key;
      }
    }
    return {};
  }

  template <typename Enum> std::string enumKeyList(const EnumOption<Enum>* opts, std::size_t n) {
    std::string list = "one of ";
    for (std::size_t i = 0; i < n; ++i) {
      if (i > 0) {
        list += ", ";
      }
      list += opts[i].key;
    }
    return list;
  }

  // Optional enum: read like enumField, but written only when the optional is
  // set (mirrors `if (x.has_value()) emit`).
  template <typename Struct, typename Enum, std::size_t N>
  Field<Struct>
  optionalEnumField(std::optional<Enum> Struct::* member, std::string_view key, const EnumOption<Enum> (&options)[N]) {
    const EnumOption<Enum>* opts = options;
    return Field<Struct>{
        key,
        [member, key, opts](const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics& diag) {
          if (auto v = tbl[key].value<std::string>()) {
            const std::string trimmed = StringUtils::trim(*v);
            if (auto parsed = enumLookup(opts, N, trimmed)) {
              out.*member = parsed;
            } else {
              diag.warn(joinPath(parentPath, key), "unknown value \"" + *v + "\"");
            }
          } else {
            warnWrongType(tbl, key, parentPath, diag, enumKeyList(opts, N));
          }
        },
        [member, key, opts](toml::table& tbl, const Struct& in) {
          if ((in.*member).has_value()) {
            tbl.insert_or_assign(key, std::string(enumKeyOf(opts, N, *(in.*member))));
          }
        },
    };
  }

  template <typename Enum, std::size_t N>
  std::vector<RowSpec::Choice> enumChoices(const EnumOption<Enum> (&options)[N]) {
    std::vector<RowSpec::Choice> choices;
    for (const auto& option : options) {
      choices.push_back({option.key, option.labelKey});
    }
    return choices;
  }

  // Enum field backed by an existing EnumOption<E>[] table. Trims input, and
  // warns (does not fail) on unknown keys — matching the legacy behavior.
  template <typename Struct, typename Enum, std::size_t N>
  Field<Struct> enumField(
      Enum Struct::* member, std::string_view key, const EnumOption<Enum> (&options)[N],
      std::optional<RowSpec> row = std::nullopt
  ) {
    const EnumOption<Enum>* opts = options;
    if (row) {
      const auto choices = enumChoices(options);
      row->choices.insert(row->choices.end(), choices.begin(), choices.end());
    }
    return Field<Struct>{
        key,
        [member, key, opts](const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics& diag) {
          if (auto v = tbl[key].value<std::string>()) {
            const std::string trimmed = StringUtils::trim(*v);
            if (auto parsed = enumLookup(opts, N, trimmed)) {
              out.*member = *parsed;
            } else {
              diag.warn(joinPath(parentPath, key), "unknown value \"" + *v + "\"");
            }
          } else {
            warnWrongType(tbl, key, parentPath, diag, enumKeyList(opts, N));
          }
        },
        [member, key, opts](toml::table& tbl, const Struct& in) {
          tbl.insert_or_assign(key, std::string(enumKeyOf(opts, N, in.*member)));
        },
        nullptr,
        std::move(row),
    };
  }

  // vector<Enum> <-> array of enum keys; pushes fallback if the parsed list is empty.
  template <typename Struct, typename Enum, std::size_t N>
  Field<Struct> enumArrayField(
      std::vector<Enum> Struct::* member, std::string_view key, const EnumOption<Enum> (&options)[N],
      std::optional<Enum> fallbackIfEmpty
  ) {
    const EnumOption<Enum>* opts = options;
    return custom<Struct>(
        key,
        [member, key, opts,
         fallbackIfEmpty](const toml::table& tbl, Struct& out, std::string_view parentPath, Diagnostics& diag) {
          if (!tbl.contains(key)) {
            return;
          }
          const auto* arr = tbl[key].as_array();
          if (arr == nullptr) {
            diag.warn(joinPath(parentPath, key), "expected an array of strings");
            return;
          }
          (out.*member).clear();
          std::size_t index = 0;
          for (const auto& item : *arr) {
            if (auto s = item.value<std::string>()) {
              const std::string trimmed = StringUtils::trim(*s);
              if (auto e = enumLookup(opts, N, trimmed)) {
                (out.*member).push_back(*e);
              } else {
                diag.warn(joinPath(parentPath, key) + '[' + std::to_string(index) + ']', "unknown value \"" + *s + "\"");
              }
            } else {
              diag.warn(joinPath(parentPath, key) + '[' + std::to_string(index) + ']', "expected a string");
            }
            ++index;
          }
          if ((out.*member).empty() && fallbackIfEmpty) {
            (out.*member).push_back(*fallbackIfEmpty);
          }
        },
        [member, key, opts](toml::table& tbl, const Struct& in) {
          toml::array arr;
          for (auto e : in.*member) {
            const std::string_view k = enumKeyOf(opts, N, e);
            if (!k.empty()) {
              arr.push_back(std::string(k));
            }
          }
          tbl.insert_or_assign(key, std::move(arr));
        }
    );
  }

} // namespace andromeda::config::schema
