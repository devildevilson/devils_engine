#include <devils_engine/lyricist/catalog.h>
#include <devils_engine/utils/error.h>
#include <devils_engine/utils/log.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <format>
#include <limits>
#include <set>
#include <utility>

namespace devils_engine::lyricist {
namespace {

constexpr auto no_entity = std::numeric_limits<size_t>::max();
// For binary64 this covers the exact fractional expansion of the smallest subnormal.
constexpr auto max_fraction_digits = std::numeric_limits<double>::digits - std::numeric_limits<double>::min_exponent;
constexpr auto number_buffer_size = std::numeric_limits<double>::max_exponent10 + max_fraction_digits + 8;
using number_buffer = std::array<char, number_buffer_size>;
using message_definitions = std::map<std::string, message_schema, std::less<>>;

constexpr std::array<std::string_view, 3> plural_cases{"one", "few", "many"};
enum class plural_category { one,
                             few,
                             many,
                             other };

size_t plural_case_count(const std::string_view language) {
  if (language == "ru") return plural_cases.size();
  if (language == "en") return 1;
  return 0;
}

template <typename Range>
size_t case_index(const Range& cases, const std::string_view name) {
  return size_t(std::ranges::find(cases, name) - cases.begin());
}

plural_category plural_case(const std::string_view language, const value& count) {
  const auto* integer = std::get_if<int64_t>(&count);
  if (language == "en") {
    const bool one = integer ? *integer == 1 || *integer == -1 : std::abs(std::get<double>(count)) == 1;
    return one ? plural_category::one : plural_category::other;
  }
  if (language != "ru") return plural_category::other;

  int last_two = 0;
  if (integer) {
    last_two = int(std::abs(*integer % 100));
  } else {
    const auto real = std::abs(std::get<double>(count));
    if (std::trunc(real) != real) return plural_category::other;
    last_two = int(std::fmod(real, 100));
  }
  const auto last = last_two % 10;
  if (last_two >= 11 && last_two <= 14) return plural_category::many;
  if (last == 1) return plural_category::one;
  if (last >= 2 && last <= 4) return plural_category::few;
  return plural_category::many;
}

const message_schema* selection_owner(const message_definitions& definitions, const std::string_view key) {
  for (auto dot = key.find('.'); dot != key.npos; dot = key.find('.', dot + 1)) {
    const auto it = definitions.find(key.substr(0, dot));
    if (it != definitions.end() && it->second.selection) return &it->second;
  }
  return nullptr;
}

bool identifier(const std::string_view name) {
  const auto alpha = [](const char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
  };
  return !name.empty() && alpha(name.front()) && std::ranges::all_of(name, [&](const char c) {
    return alpha(c) || (c >= '0' && c <= '9');
  });
}

bool message_key(std::string_view key) {
  for (;;) {
    const auto dot = key.find('.');
    if (!identifier(key.substr(0, dot))) return false;
    if (dot == key.npos) return true;
    key.remove_prefix(dot + 1);
  }
}

bool language_code(const std::string_view code) {
  return !code.empty() && std::ranges::all_of(code, [](const char c) {
    return c >= 'a' && c <= 'z';
  });
}

void validate_schema(const catalog_schema& schema) {
  std::set<std::string_view> terms;
  for (const auto& term : schema.terms) {
    if (!identifier(term) || !terms.insert(term).second) {
      utils::error{}("lyricist schema: expected unique term identifier, got '{}'", term);
    }
  }

  std::set<std::string_view> types{"text", "integer", "real", "choice"};
  for (const auto& entity : schema.entities) {
    if (!identifier(entity.type) || !types.insert(entity.type).second) {
      utils::error{}("lyricist schema: expected unique entity type, got '{}'", entity.type);
    }
    std::set<std::string_view> properties;
    for (const auto& property : entity.properties) {
      if ((!property.name.empty() && !identifier(property.name)) || !properties.insert(property.name).second) {
        utils::error{}("lyricist schema for '{}': expected unique property, got '{}'", entity.type, property.name);
      }
      std::set<std::string_view> forms;
      for (const auto& form : property.forms) {
        if (!identifier(form) || !forms.insert(form).second) {
          utils::error{}("lyricist schema for '{}.{}': expected unique form, got '{}'", entity.type, property.name, form);
        }
      }
    }
    if (!properties.contains("")) {
      utils::error{}("lyricist schema for '{}': default label property is required", entity.type);
    }
  }
}

tone numeric_tone(const bool zero, const bool negative, const good_sign good) {
  if (zero || good == good_sign::neither) return tone::neutral;
  return negative == (good == good_sign::negative) ? tone::favorable : tone::unfavorable;
}

std::string_view number_text(const number_buffer& buffer, const std::to_chars_result result,
                             const std::string_view key, const std::string_view argument) {
  if (result.ec != std::errc{}) {
    utils::error{}("lyricist key '{}', argument '{}': number formatting failed in {} bytes", key, argument, buffer.size());
  }
  return {buffer.data(), size_t(result.ptr - buffer.data())};
}

std::string_view shift_percent(number_buffer& buffer, const size_t length, const int decimals) {
  auto* first = buffer.data();
  auto* end = first + length;
  auto* point = std::find(first, end, '.');
  // Formatting at two extra fractional places rounds once at the requested percent precision.
  // Shifting the radix point keeps even the largest finite input representable.
  std::rotate(point, point + 1, point + 3);
  const auto* integer_end = point + 2;
  if (decimals == 0) --end; // The relocated point now sits at the end.
  *end++ = '%';

  const bool negative = *first == '-';
  auto* digits = first + size_t(negative);
  while (digits + 1 < integer_end && *digits == '0') {
    ++digits;
  }
  if (negative) *--digits = '-';
  return {digits, size_t(end - digits)};
}

std::string quoted(const std::string_view text, const std::string_view language) {
  return language == "ru" ? std::format("«{}»", text) : std::format("“{}”", text);
}

// Read markup escapes after the TAVL reader has decoded the string itself.
bool append_escape(std::string& output, const std::string_view text, size_t& cursor, const bool in_term) {
  const auto rest = text.substr(cursor);
  if (rest.starts_with("\\%%")) {
    output += "%%";
    cursor += 3;
    return true;
  }
  if (rest.starts_with("\\\\") || (in_term && rest.starts_with("\\}"))) {
    output += rest[1];
    cursor += 2;
    return true;
  }
  return false;
}

} // namespace

catalog::compiled_template catalog::compile_template(const translation& input, const resource_source& source,
                                                     const size_t source_index, const entry& definition,
                                                     const catalog_schema& schema) {
  const std::string_view text = input.text;
  auto fail = [&](const size_t position, const std::string_view value, const std::string_view expected) {
    utils::error{}("lyricist language '{}' key '{}' module '{}' file '{}' template byte {}: '{}', expected {}",
                   input.language, input.key, source.module, source.file, position + 1, value, expected);
  };
  if (text.find_first_not_of(" \t\r\n\f\v") == text.npos) fail(0, "empty translation", "nonempty translation text");

  auto modifiers = [&](instruction& op, std::string_view list, const size_t position, const bool slot) {
    while (!list.empty()) {
      list.remove_prefix(1); // Each item starts with '|'.
      const auto separator = list.find('|');
      const auto name = list.substr(0, separator);
      const auto colon = name.find(':');
      const auto mode = name.substr(0, colon);
      if (name == "bold" && !op.style.bold) {
        op.style.bold = true;
      } else if (name == "italic" && !op.style.italic) {
        op.style.italic = true;
      } else if (name == "quoted" && slot && !op.quoted) {
        op.quoted = true;
      } else if (slot && (mode == "fixed" || mode == "percent")) {
        if (op.number != number_format::shortest) fail(position, name, "one numeric format per slot");
        if (colon == name.npos) fail(position, name, "'fixed:N' or 'percent:N'");
        const auto precision = name.substr(colon + 1);
        unsigned decimals = 0;
        const auto [end, error] = std::from_chars(precision.data(), precision.data() + precision.size(), decimals);
        if (error != std::errc{} || end != precision.data() + precision.size() || decimals > unsigned(max_fraction_digits)) {
          fail(position, name, std::format("fraction digit count in [0, {}]", max_fraction_digits));
        }
        op.decimals = int(decimals);
        op.number = mode == "fixed" ? number_format::fixed : number_format::percent;
      } else {
        fail(position, name, slot ? "unique 'bold', 'italic' or 'quoted' modifier, or 'fixed:N'/'percent:N' format" : "unique 'bold' or 'italic' style");
      }
      list = list.substr(std::min(separator, list.size()));
    }
  };

  compiled_template result;
  result.source = source_index;
  std::vector<bool> used(definition.arguments.size());
  if (definition.selector) used[*definition.selector] = true;

  for (size_t cursor = 0; cursor < text.size();) {
    const auto start = cursor;
    if (!text.substr(cursor).starts_with("%%")) {
      const auto offset = result.text.size();
      do {
        if (!append_escape(result.text, text, cursor, false)) result.text += text[cursor++];
      } while (cursor < text.size() && !text.substr(cursor).starts_with("%%"));
      result.code.push_back({operation::literal, offset, result.text.size() - offset});
      continue;
    }

    const auto open = text.find_first_of("{}%\n\r \\", cursor + 2);
    if (open == text.npos || text[open] != '{') {
      fail(start, text.substr(start, open - start), "'{' after %% or a term identifier");
    }
    const auto name = text.substr(cursor + 2, open - cursor - 2);
    cursor = open + 1;
    if (!name.empty()) {
      instruction op{.offset = result.text.size()};
      if (name.starts_with('|')) {
        modifiers(op, name, start, false);
      } else {
        const auto term = std::ranges::find(schema.terms, name);
        if (term == schema.terms.end()) fail(start, name, "registered term");
        op.op = operation::term;
        op.index = size_t(term - schema.terms.begin());
      }
      while (cursor < text.size() && text[cursor] != '}') {
        if (text.substr(cursor).starts_with("%%") || text[cursor] == '{') {
          fail(cursor, text.substr(cursor, 1), "label text or closing '}'");
        }
        if (!append_escape(result.text, text, cursor, true)) result.text += text[cursor++];
      }
      if (cursor == text.size()) fail(start, text.substr(start), "closing '}' for label");
      op.length = result.text.size() - op.offset;
      if (op.length == 0) fail(start, name, "nonempty label");
      result.code.push_back(op);
      ++cursor;
      continue;
    }

    const auto close = text.find('}', cursor);
    if (close == text.npos) fail(start, text.substr(start), "closing '}' for argument");
    const auto body = text.substr(cursor, close - cursor);
    const auto separator = body.find('|');
    auto path = body.substr(0, separator);
    instruction op{.op = operation::argument};
    if (separator != body.npos) modifiers(op, body.substr(separator), start, true);
    const auto colon = path.find(':');
    const auto form = colon == path.npos ? std::string_view{} : path.substr(colon + 1);
    path = path.substr(0, colon);
    const auto dot = path.find('.');
    const auto property = dot == path.npos ? std::string_view{} : path.substr(dot + 1);
    const auto slot = path.substr(0, dot);
    if (!identifier(slot) || (dot != path.npos && !identifier(property)) ||
        (colon != path.npos && !identifier(form))) {
      fail(start, body, "slot[.property][:form][|modifier ...]");
    }
    const auto arg = std::ranges::find(definition.arguments, slot, &argument_schema::name);
    if (arg == definition.arguments.end()) fail(start, slot, "declared argument slot");

    const auto index = size_t(arg - definition.arguments.begin());
    op.index = index;
    if (op.number != number_format::shortest && arg->type != "real") fail(start, body, "numeric format for a real argument");
    const bool numeric = arg->type == "integer" || arg->type == "real";
    const auto entity = definition.entity_types[index];
    if (entity != no_entity) {
      const auto& properties = schema.entities[entity].properties;
      const auto prop = std::ranges::find(properties, property, &entity_property::name);
      if (prop == properties.end()) fail(start, body, std::format("property registered for type '{}'", arg->type));
      op.property = size_t(prop - properties.begin());
      if (!form.empty()) {
        const auto found_form = std::ranges::find(prop->forms, form);
        if (found_form == prop->forms.end()) fail(start, body, std::format("form registered for type '{}'", arg->type));
        op.form = size_t(found_form - prop->forms.begin()) + 1;
      }
    } else if (!form.empty() || !property.empty() || (op.quoted && numeric)) {
      fail(start, body, std::format("operation compatible with type '{}'", arg->type));
    }
    used[index] = true;
    result.code.push_back(op);
    cursor = close + 1;
  }

  for (size_t i = 0; i < used.size(); ++i) {
    if (!used[i] && definition.arguments[i].required_in_translation) {
      fail(text.size(), definition.arguments[i].name, "required argument in translation");
    }
  }
  return result;
}

catalog catalog::compile(const catalog_schema& schema, const std::span<const catalog_layer> layers,
                         const std::string_view fallback, const std::span<const std::string_view> required_keys) {
  validate_schema(schema);
  if (!language_code(fallback)) utils::error{}("lyricist fallback '{}': expected lowercase language code", fallback);

  catalog result;
  result.entities_ = schema.entities;
  result.terms_ = schema.terms;
  message_definitions definitions;
  for (const auto& spec : schema.messages) {
    if (!message_key(spec.key) || !definitions.emplace(spec.key, spec).second) {
      utils::error{}("lyricist schema: expected unique dotted message key, got '{}'", spec.key);
    }
  }
  for (const auto key : required_keys) {
    if (!message_key(key)) utils::error{}("lyricist required key '{}': expected dotted message key", key);
    definitions.try_emplace(std::string(key));
  }
  for (const auto& [key, spec] : definitions) {
    if (const auto* owner = selection_owner(definitions, key)) {
      utils::error{}("lyricist schema key '{}': '{}' reserves its subkeys for translation branches", key, owner->key);
    }
  }

  std::set<std::string, std::less<>> languages;
  languages.emplace(fallback);
  for (const auto& layer : layers) {
    for (const auto& code : layer.languages) {
      if (!language_code(code)) {
        utils::error{}("lyricist module '{}' file '{}': invalid language '{}', expected lowercase language code",
                       layer.source.module, layer.source.file, code);
      }
      languages.insert(code);
    }
    for (const auto& input : layer.translations) {
      if (!language_code(input.language) || !message_key(input.key)) {
        utils::error{}("lyricist module '{}' file '{}': invalid language '{}' or message key '{}'",
                       layer.source.module, layer.source.file, input.language, input.key);
      }
      if (!selection_owner(definitions, input.key)) definitions.try_emplace(input.key);
      languages.insert(input.language);
    }
  }

  for (auto& [key, spec] : definitions) {
    entry definition{key, std::move(spec.arguments), {}};
    std::set<std::string_view> names;
    for (const auto& arg : definition.arguments) {
      if (!identifier(arg.name) || !names.insert(arg.name).second) {
        utils::error{}("lyricist schema for '{}': expected unique argument name, got '{}'", key, arg.name);
      }
      const auto entity = std::ranges::find(schema.entities, arg.type, &entity_schema::type);
      if (entity == schema.entities.end() && arg.type != "text" && arg.type != "integer" && arg.type != "real" && arg.type != "choice") {
        utils::error{}("lyricist schema for '{}', argument '{}': unknown type '{}'", key, arg.name, arg.type);
      }
      if (arg.type != "integer" && arg.type != "real" && arg.benefit != good_sign::neither) {
        utils::error{}("lyricist schema for '{}', argument '{}': numeric polarity requires integer or real, got '{}'",
                       key, arg.name, arg.type);
      }
      if ((arg.type == "choice") != !arg.choices.empty()) {
        utils::error{}("lyricist schema for '{}', argument '{}': a choice domain is required for type 'choice' and reserved for it",
                       key, arg.name);
      }
      std::set<std::string_view> choices;
      for (const auto& choice : arg.choices) {
        if (!identifier(choice) || !choices.insert(choice).second) {
          utils::error{}("lyricist schema for '{}', argument '{}': expected unique choice identifier, got '{}'", key, arg.name, choice);
        }
      }
      definition.entity_types.push_back(entity == schema.entities.end() ? no_entity : size_t(entity - schema.entities.begin()));
    }
    if (spec.selection) {
      const auto& selection = *spec.selection;
      const auto arg = std::ranges::find(definition.arguments, selection.argument, &argument_schema::name);
      const bool plural = selection.kind == selection_kind::plural;
      if (arg == definition.arguments.end() ||
          (plural ? arg->type != "integer" && arg->type != "real" : arg->type != "choice")) {
        utils::error{}("lyricist schema for '{}': selector '{}' must name a declared {} argument",
                       key, selection.argument, plural ? "numeric" : "choice");
      }
      definition.selector = size_t(arg - definition.arguments.begin());
      definition.selection = selection.kind;
    }
    result.keys_.emplace(key, message_id(result.entries_.size()));
    result.entries_.push_back(std::move(definition));
  }
  for (const auto& code : languages) {
    if (code == fallback) result.fallback_ = language_id(result.languages_.size());
    result.languages_.push_back({code, std::vector<program>(result.entries_.size())});
  }

  for (const auto& layer : layers) {
    const auto source_index = result.sources_.size();
    result.sources_.push_back(layer.source);
    std::set<std::pair<std::string_view, std::string_view>> seen;
    for (const auto& input : layer.translations) {
      if (!seen.emplace(input.language, input.key).second) {
        utils::error{}("lyricist language '{}' key '{}' module '{}' file '{}': duplicate translation",
                       input.language, input.key, layer.source.module, layer.source.file);
      }
      const auto language = size_t(*result.find_language(input.language));
      const auto* owner = selection_owner(definitions, input.key);
      const auto id = size_t(*result.find(owner ? owner->key : input.key));
      const auto& definition = result.entries_[id];
      if (definition.selector && !owner) {
        utils::error{}("lyricist language '{}' key '{}' module '{}' file '{}': expected a table of branches with 'other'",
                       input.language, input.key, layer.source.module, layer.source.file);
      }
      const auto branch = owner ? std::string_view(input.key).substr(owner->key.size() + 1) : std::string_view("other");
      size_t variant = 0;
      if (branch != "other") {
        const auto plural = std::span(plural_cases).first(plural_case_count(input.language));
        const auto choices = std::span(definition.arguments[*definition.selector].choices);
        const bool use_plural = definition.selection == selection_kind::plural;
        variant = use_plural ? case_index(plural, branch) : case_index(choices, branch);
        if (variant == (use_plural ? plural.size() : choices.size())) {
          utils::error{}("lyricist language '{}' key '{}' module '{}' file '{}': unknown branch '{}' for selector '{}'",
                         input.language, definition.key, layer.source.module, layer.source.file, branch,
                         definition.arguments[*definition.selector].name);
        }
      }
      auto compiled = compile_template(input, layer.source, source_index, definition, schema);
      auto& slot = result.languages_[language].slots[id];
      if (branch == "other") {
        if (!slot.other) slot.other.emplace(std::move(compiled));
      } else {
        if (slot.variants.size() <= variant) slot.variants.resize(variant + 1);
        if (!slot.variants[variant]) slot.variants[variant].emplace(std::move(compiled));
      }
    }
  }
  for (const auto& lang : result.languages_) {
    for (size_t id = 0; id < result.entries_.size(); ++id) {
      const auto& slot = lang.slots[id];
      if (!slot.other && !slot.variants.empty()) {
        const auto branch = std::ranges::find_if(slot.variants, [](const auto& variant) {
          return variant.has_value();
        });
        const auto& source = result.sources_[branch->value().source];
        utils::error{}("lyricist language '{}' key '{}' module '{}' file '{}': missing required branch 'other'",
                       lang.code, result.entries_[id].key, source.module, source.file);
      }
    }
  }
  for (size_t id = 0; id < result.entries_.size(); ++id) {
    if (!result.get_language(result.fallback_).slots[id].other) {
      utils::error{}("lyricist fallback language '{}': missing required key '{}'", fallback, result.entries_[id].key);
    }
  }
  for (size_t i = 0; i < result.languages_.size(); ++i) {
    const auto language = language_id(i);
    if (language == result.fallback_) continue;
    for (const auto key : result.fallback_keys(language)) {
      utils::warn("lyricist language '{}': missing key '{}', using fallback '{}'", result.languages_[i].code, key, fallback);
    }
  }
  return result;
}

std::optional<message_id> catalog::find(const std::string_view key) const {
  const auto it = keys_.find(key);
  if (it == keys_.end()) return std::nullopt;
  return it->second;
}

std::optional<language_id> catalog::find_language(const std::string_view code) const {
  const auto it = std::ranges::lower_bound(languages_, code, {}, &language::code);
  if (it == languages_.end() || it->code != code) return std::nullopt;
  return language_id(it - languages_.begin());
}

const catalog::entry& catalog::definition(const message_id id) const {
  if (size_t(id) >= entries_.size()) utils::error{}("lyricist message index {} outside {} entries", size_t(id), entries_.size());
  return entries_[size_t(id)];
}

const catalog::language& catalog::get_language(const language_id id) const {
  if (size_t(id) >= languages_.size()) utils::error{}("lyricist language index {} outside {} languages", size_t(id), languages_.size());
  return languages_[size_t(id)];
}

std::string_view catalog::key(const message_id id) const {
  return definition(id).key;
}

std::span<const argument_schema> catalog::arguments(const message_id id) const {
  return definition(id).arguments;
}

std::vector<std::string_view> catalog::fallback_keys(const language_id language) const {
  const auto& slots = get_language(language).slots;
  std::vector<std::string_view> keys;
  for (size_t i = 0; i < slots.size(); ++i) {
    if (!slots[i].other) keys.push_back(entries_[i].key);
  }
  return keys;
}

const catalog::language& catalog::template_language(const language_id language, const message_id id) const {
  const auto& lang = get_language(language);
  return lang.slots[size_t(id)].other ? lang : get_language(fallback_);
}

const catalog::compiled_template& catalog::select(const language& language, const message_id id, const entry& definition,
                                                  const std::span<const value> values) {
  const auto& program = language.slots[size_t(id)];
  if (definition.selector && !program.variants.empty()) {
    const auto index = *definition.selector;
    const auto variant = definition.selection == selection_kind::plural
                           ? size_t(plural_case(language.code, values[index]))
                           : case_index(definition.arguments[index].choices, std::get<std::string>(values[index]));
    if (variant < program.variants.size() && program.variants[variant]) return *program.variants[variant];
  }
  return *program.other;
}

const resource_source& catalog::source(const language_id language, const message_id id) const {
  definition(id);
  return sources_[template_language(language, id).slots[size_t(id)].other->source];
}

const resource_source& catalog::source(const language_id language, const message_id id, const std::span<const value> values) const {
  const auto& spec = definition(id);
  if (const auto error = argument_error(spec, values); !error.empty()) utils::error{}("{}", error);
  return sources_[select(template_language(language, id), id, spec, values).source];
}

std::string catalog::argument_error(const entry& spec, const std::span<const value> values) {
  if (values.size() != spec.arguments.size()) {
    return std::format("lyricist key '{}': got {} values, expected {}", spec.key, values.size(), spec.arguments.size());
  }
  for (size_t i = 0; i < values.size(); ++i) {
    const auto& arg = spec.arguments[i];
    const auto* entity = std::get_if<entity_ref>(&values[i]);
    const auto* text = std::get_if<std::string>(&values[i]);
    const bool valid = arg.type == "integer"                        ? std::holds_alternative<int64_t>(values[i])
                       : arg.type == "real"                         ? std::holds_alternative<double>(values[i])
                       : arg.type == "text" || arg.type == "choice" ? text != nullptr
                                                                    : entity != nullptr && entity->type == arg.type;
    if (!valid) return std::format("lyricist key '{}', argument '{}': expected value of type '{}'", spec.key, arg.name, arg.type);
    if (arg.type == "choice" && case_index(arg.choices, *text) == arg.choices.size()) {
      return std::format("lyricist key '{}', argument '{}': undeclared choice '{}'", spec.key, arg.name, *text);
    }
    const auto* real = std::get_if<double>(&values[i]);
    if (real != nullptr && !std::isfinite(*real)) {
      return std::format("lyricist key '{}', argument '{}': {} is not a finite real value", spec.key, arg.name, *real);
    }
  }
  return {};
}

message catalog::format(const language_id language, const message_id id, const std::span<const value> values,
                        const entity_reader& read_entity) const {
  if (size_t(id) >= entries_.size()) {
    return message::placeholder({}, std::format("lyricist message index {} outside {} entries", size_t(id), entries_.size()));
  }
  const auto& spec = definition(id);
  if (size_t(language) >= languages_.size()) {
    return message::placeholder(spec.key,
                                std::format("lyricist language index {} outside {} languages", size_t(language), languages_.size()));
  }
  const auto& lang = template_language(language, id);
  if (auto error = argument_error(spec, values); !error.empty()) {
    return message::placeholder(spec.key, std::move(error), lang.code);
  }
  const auto& code = select(lang, id, spec, values);
  message result{lang.code, {}};

  number_buffer buffer;
  result.fragments.reserve(code.code.size());
  for (const auto& op : code.code) {
    fragment part;
    part.style = op.style;
    if (op.op == operation::literal || op.op == operation::term) {
      part.text = code.text.substr(op.offset, op.length);
      if (op.op == operation::term) part.term = terms_[op.index];
    } else if (const auto* number = std::get_if<int64_t>(&values[op.index])) {
      const auto& argument = spec.arguments[op.index];
      const auto converted = std::to_chars(buffer.data(), buffer.data() + buffer.size(), *number);
      part.text.assign(number_text(buffer, converted, spec.key, argument.name));
      part.number_tone = numeric_tone(*number == 0, *number < 0, argument.benefit);
    } else if (const auto* real = std::get_if<double>(&values[op.index])) {
      const auto& argument = spec.arguments[op.index];
      const bool percent = op.number == number_format::percent;
      auto* const end = buffer.data() + buffer.size() - size_t(percent);
      const auto converted = op.number == number_format::shortest
                               ? std::to_chars(buffer.data(), end, *real, std::chars_format::fixed)
                               : std::to_chars(buffer.data(), end, *real, std::chars_format::fixed, op.decimals + (percent ? 2 : 0));
      auto text = number_text(buffer, converted, spec.key, argument.name);
      if (percent) text = shift_percent(buffer, text.size(), op.decimals);

      const bool zero = text.find_first_of("123456789") == text.npos;
      const bool negative = text.starts_with('-');
      if (zero && negative) text.remove_prefix(1);
      part.text.assign(text);
      part.number_tone = numeric_tone(zero, negative, argument.benefit);
    } else if (const auto* text = std::get_if<std::string>(&values[op.index])) {
      part.text = *text;
    } else {
      const auto& entity = std::get<entity_ref>(values[op.index]);
      if (!read_entity) {
        return message::placeholder(spec.key,
                                    std::format("lyricist key '{}': missing reader for entity type '{}'", spec.key, entity.type), lang.code);
      }
      const auto& property = entities_[spec.entity_types[op.index]].properties[op.property];
      const std::string_view form = op.form == 0 ? std::string_view{} : property.forms[op.form - 1];
      auto label = read_entity(entity, property.name, form, result.language);
      part.text = std::move(label.text);
      part.icon = std::move(label.icon);
      if (label.visible_id) part.link = entity_ref{entity.type, *label.visible_id};
    }
    if (op.quoted) part.text = quoted(part.text, result.language);
    result.fragments.push_back(std::move(part));
  }
  return result;
}

message message::placeholder(const std::string_view key, std::string error, const std::string_view language) {
  message result{std::string(language), {}, std::move(error)};
  fragment part;
  part.text = std::format("[{}]", key.empty() ? "localization" : key);
  result.fragments.push_back(std::move(part));
  return result;
}

std::string message::plain_text() const {
  std::string result;
  for (const auto& part : fragments) {
    result += part.text;
  }
  return result;
}

} // namespace devils_engine::lyricist
