#include <devils_engine/lyricist/lua_catalog.h>
#include <devils_engine/utils/error.h>

#include <algorithm>
#include <utility>

namespace devils_engine::lyricist {
namespace {

value read_value(const std::string_view key, const argument_schema& spec, const sol::object& item) {
  if (spec.type == "text" && item.get_type() == sol::type::string) return item.as<std::string>();
  if (spec.type == "integer" && item.get_type() == sol::type::number) {
    const auto guard = sol::stack::push_pop(item);
    if (lua_isinteger(item.lua_state(), -1)) return item.as<int64_t>();
  }
  if (item.get_type() == sol::type::userdata && item.is<entity_ref>()) return item.as<const entity_ref&>();
  utils::error{}("lyricist Lua key '{}', argument '{}': expected '{}'", key, spec.name, spec.type);
}

} // namespace

lua_catalog::lua_catalog(const catalog& translations, const language_id language, entity_reader read_entity)
  : translations_(translations), language_(language), read_entity_(std::move(read_entity)) {}

void lua_catalog::bind(sol::table env) {
  env.set_function("localize", &lua_catalog::localize, this);
}

void lua_catalog::select_language(const language_id language) noexcept {
  language_ = language;
}

sol::table lua_catalog::localize(const std::string& key, const sol::optional<sol::table> args,
                                 const sol::this_state state) const {
  const auto id = translations_.find(key);
  if (!id) utils::error{}("lyricist Lua key '{}': expected a key in the compiled catalog", key);
  const auto specs = translations_.arguments(*id);
  std::vector<value> values;
  values.reserve(specs.size());
  if (args) {
    for (const auto& [name, object] : *args) {
      if (name.get_type() != sol::type::string) {
        utils::error{}("lyricist Lua key '{}': expected named arguments", key);
      }
      const auto field = name.as<std::string_view>();
      if (std::ranges::find(specs, field, &argument_schema::name) == specs.end()) {
        utils::error{}("lyricist Lua key '{}': undeclared argument '{}'", key, field);
      }
    }
    for (const auto& spec : specs) {
      values.push_back(read_value(key, spec, args->raw_get<sol::object>(spec.name)));
    }
  }

  const auto localized = translations_.format(language_, *id, values, read_entity_);
  sol::state_view lua(state);
  auto parts = lua.create_table();
  size_t index = 1;
  for (const auto& part : localized.fragments) {
    auto item = lua.create_table_with("text", part.text);
    if (part.style.bold) item["bold"] = true;
    if (part.style.italic) item["italic"] = true;
    if (!part.term.empty()) item["term"] = part.term;
    if (!part.icon.empty()) item["icon"] = part.icon;
    if (part.link) {
      item["link"] = lua.create_table_with("type", part.link->type, "id", std::to_string(part.link->id));
    }
    if (part.number_tone != tone::neutral) {
      item["tone"] = part.number_tone == tone::favorable ? "favorable" : "unfavorable";
    }
    parts[index] = std::move(item);
    ++index;
  }
  return lua.create_table_with("text", localized.plain_text(), "language", localized.language, "fragments", parts);
}

} // namespace devils_engine::lyricist
