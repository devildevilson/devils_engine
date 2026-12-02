#include <devils_engine/lyricist/catalog.h>
#include <devils_engine/utils/error.h>

#include <algorithm>
#include <format>
#include <limits>
#include <set>
#include <utility>

namespace devils_engine::lyricist {
namespace {

constexpr auto no_entity = std::numeric_limits<size_t>::max();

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

  std::set<std::string_view> types{"text", "integer"};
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

tone integer_tone(const int64_t number, const good_sign good) {
  if (number == 0 || good == good_sign::neither) return tone::neutral;
  return (number < 0) == (good == good_sign::negative) ? tone::favorable : tone::unfavorable;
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

catalog::program catalog::compile_template(const translation& input, const resource_source& source,
                                           const size_t source_index, const entry& definition,
                                           const catalog_schema& schema) {
  const std::string_view text = input.text;
  auto fail = [&](const size_t position, const std::string_view value, const std::string_view expected) {
    utils::error{}("lyricist language '{}' key '{}' module '{}' file '{}' template byte {}: '{}', expected {}",
                   input.language, input.key, source.module, source.file, position + 1, value, expected);
  };

  auto modifiers = [&](instruction& op, std::string_view list, const size_t position, const bool slot) {
    while (!list.empty()) {
      list.remove_prefix(1); // Each item starts with '|'.
      const auto separator = list.find('|');
      const auto name = list.substr(0, separator);
      if (name == "bold" && !op.style.bold) {
        op.style.bold = true;
      } else if (name == "italic" && !op.style.italic) {
        op.style.italic = true;
      } else if (name == "quoted" && slot && !op.quoted) {
        op.quoted = true;
      } else {
        fail(position, name, slot ? "unique 'bold', 'italic' or 'quoted' modifier" : "unique 'bold' or 'italic' style");
      }
      list = list.substr(std::min(separator, list.size()));
    }
  };

  program result;
  result.source = source_index;
  std::vector<bool> used(definition.arguments.size());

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
    } else if (!form.empty() || !property.empty() || (op.quoted && arg->type == "integer")) {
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
  std::map<std::string, std::vector<argument_schema>, std::less<>> definitions;
  for (const auto& spec : schema.messages) {
    if (!message_key(spec.key) || !definitions.emplace(spec.key, spec.arguments).second) {
      utils::error{}("lyricist schema: expected unique dotted message key, got '{}'", spec.key);
    }
  }
  for (const auto key : required_keys) {
    if (!message_key(key)) utils::error{}("lyricist required key '{}': expected dotted message key", key);
    definitions.try_emplace(std::string(key));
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
      definitions.try_emplace(input.key);
      languages.insert(input.language);
    }
  }

  for (auto& [key, args] : definitions) {
    entry definition{key, std::move(args), {}};
    std::set<std::string_view> names;
    for (const auto& arg : definition.arguments) {
      if (!identifier(arg.name) || !names.insert(arg.name).second) {
        utils::error{}("lyricist schema for '{}': expected unique argument name, got '{}'", key, arg.name);
      }
      const auto entity = std::ranges::find(schema.entities, arg.type, &entity_schema::type);
      if (entity == schema.entities.end() && arg.type != "text" && arg.type != "integer") {
        utils::error{}("lyricist schema for '{}', argument '{}': unknown type '{}'", key, arg.name, arg.type);
      }
      if (arg.type != "integer" && arg.benefit != good_sign::neither) {
        utils::error{}("lyricist schema for '{}', argument '{}': numeric polarity requires integer, got '{}'",
                       key, arg.name, arg.type);
      }
      definition.entity_types.push_back(entity == schema.entities.end() ? no_entity : size_t(entity - schema.entities.begin()));
    }
    result.keys_.emplace(key, message_id(result.entries_.size()));
    result.entries_.push_back(std::move(definition));
  }
  for (const auto& code : languages) {
    if (code == fallback) result.fallback_ = language_id(result.languages_.size());
    result.languages_.push_back({code, std::vector<std::optional<program>>(result.entries_.size())});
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
      const auto id = size_t(*result.find(input.key));
      auto compiled = compile_template(input, layer.source, source_index, result.entries_[id], schema);
      auto& slot = result.languages_[language].slots[id];
      if (!slot) slot.emplace(std::move(compiled));
    }
  }
  for (size_t id = 0; id < result.entries_.size(); ++id) {
    if (!result.get_language(result.fallback_).slots[id]) {
      utils::error{}("lyricist fallback language '{}': missing required key '{}'", fallback, result.entries_[id].key);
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

std::span<const argument_schema> catalog::arguments(const message_id id) const {
  return definition(id).arguments;
}

std::vector<std::string_view> catalog::fallback_keys(const language_id language) const {
  const auto& slots = get_language(language).slots;
  std::vector<std::string_view> keys;
  for (size_t i = 0; i < slots.size(); ++i) {
    if (!slots[i]) keys.push_back(entries_[i].key);
  }
  return keys;
}

const catalog::program& catalog::select(const language_id language, const message_id id) const {
  const auto& slot = get_language(language).slots[size_t(id)];
  return slot ? *slot : *get_language(fallback_).slots[size_t(id)];
}

const resource_source& catalog::source(const language_id language, const message_id id) const {
  definition(id);
  return sources_[select(language, id).source];
}

message catalog::format(const language_id language, const message_id id, const std::span<const value> values,
                        const entity_reader& read_entity) const {
  const auto& spec = definition(id);
  const auto& lang = get_language(language);
  const auto& code = select(language, id);
  message result{lang.slots[size_t(id)] ? lang.code : get_language(fallback_).code, {}};

  if (values.size() != spec.arguments.size()) {
    utils::error{}("lyricist key '{}': got {} values, expected {}", spec.key, values.size(), spec.arguments.size());
  }
  for (size_t i = 0; i < values.size(); ++i) {
    const auto& arg = spec.arguments[i];
    const auto* entity = std::get_if<entity_ref>(&values[i]);
    const bool valid = arg.type == "integer" ? std::holds_alternative<int64_t>(values[i])
                       : arg.type == "text"  ? std::holds_alternative<std::string>(values[i])
                                             : entity != nullptr && entity->type == arg.type;
    if (!valid) utils::error{}("lyricist key '{}', argument '{}': expected value of type '{}'", spec.key, arg.name, arg.type);
  }

  result.fragments.reserve(code.code.size());
  for (const auto& op : code.code) {
    fragment part;
    part.style = op.style;
    if (op.op == operation::literal || op.op == operation::term) {
      part.text = code.text.substr(op.offset, op.length);
      if (op.op == operation::term) part.term = terms_[op.index];
    } else if (const auto* number = std::get_if<int64_t>(&values[op.index])) {
      part.text = std::to_string(*number);
      part.number_tone = integer_tone(*number, spec.arguments[op.index].benefit);
    } else if (const auto* text = std::get_if<std::string>(&values[op.index])) {
      part.text = *text;
    } else {
      const auto& entity = std::get<entity_ref>(values[op.index]);
      if (!read_entity) utils::error{}("lyricist key '{}': missing reader for entity type '{}'", spec.key, entity.type);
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

std::string message::plain_text() const {
  std::string result;
  for (const auto& part : fragments) {
    result += part.text;
  }
  return result;
}

} // namespace devils_engine::lyricist
