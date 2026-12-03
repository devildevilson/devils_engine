#include <devils_engine/lyricist/lua_catalog.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <limits>
#include <utility>

namespace devils_engine::lyricist {
namespace {

std::optional<lua_Integer> lua_integer(const sol::object& item) {
  if (item.valid() && item.get_type() == sol::type::number) {
    const auto guard = sol::stack::push_pop(item);
    auto* const state = item.lua_state();
    if (lua_isinteger(state, -1)) return lua_tointeger(state, -1);
  }
  return std::nullopt;
}

std::optional<value> read_value(const argument_schema& spec, const sol::object& item) {
  if (!item.valid()) return std::nullopt;
  if ((spec.type == "text" || spec.type == "choice") && item.get_type() == sol::type::string) return item.as<std::string>();
  if (spec.type == "integer") {
    if (const auto integer = lua_integer(item)) return int64_t(*integer);
  }
  if (spec.type == "real" && item.get_type() == sol::type::number) return item.as<double>();
  if (item.get_type() == sol::type::userdata && item.is<entity_ref>()) return item.as<const entity_ref&>();
  return std::nullopt;
}

} // namespace

lua_catalog::lua_catalog(const catalog& translations, const language_id language, entity_reader read_entity)
  : translations_(translations), language_(language), read_entity_(std::move(read_entity)) {}

void lua_catalog::bind(sol::table env) {
  auto l = env.create_named("l");
  l.set_function("key", &lua_catalog::lookup_key, this);
  auto methods = sol::state_view(env.lua_state()).create_table();
  methods.set_function(sol::meta_function::call, &lua_catalog::call, this);
  l[sol::metatable_key] = methods;
  env.set_function("localize", &lua_catalog::localize, this);
}

void lua_catalog::select_language(const language_id language) noexcept {
  language_ = language;
}

sol::object lua_catalog::lookup_key(const sol::object& key, const sol::this_state state) const {
  if (!key.valid() || key.get_type() != sol::type::string) return sol::make_object(state, sol::lua_nil);
  const auto id = translations_.find(key.as<std::string_view>());
  if (id && std::in_range<lua_Integer>(size_t(*id))) return sol::make_object(state, lua_Integer(*id));
  return key;
}

sol::table lua_catalog::call(const sol::table&, const sol::object& key, const sol::object& args,
                             const sol::this_state state) const {
  return localize(key, args, state);
}

message lua_catalog::format(const sol::object& item, const sol::object& args) const {
  message_id id;
  if (item.valid() && item.get_type() == sol::type::string) {
    const auto key = item.as<std::string_view>();
    const auto resolved = translations_.find(key);
    if (!resolved) {
      return message::placeholder(key, std::format("lyricist Lua key '{}': missing from the compiled catalog", key));
    }
    id = *resolved;
  } else if (const auto integer = lua_integer(item); integer && std::in_range<size_t>(*integer)) {
    id = message_id(*integer);
    if (size_t(id) >= translations_.message_count()) return translations_.format(language_, id);
  } else {
    return message::placeholder({}, "lyricist Lua l expects a string key or a nonnegative message index from l.key");
  }
  const auto key = translations_.key(id);
  const auto specs = translations_.arguments(id);
  std::vector<value> values;
  if (args.valid()) {
    if (args.get_type() != sol::type::table) {
      return message::placeholder(key, std::format("lyricist Lua key '{}': expected a table of arguments", key));
    }
    const auto table = args.as<sol::table>();
    for (const auto& [name, object] : table) {
      if (name.get_type() != sol::type::string) {
        return message::placeholder(key, std::format("lyricist Lua key '{}': expected named arguments", key));
      }
      const auto field = name.as<std::string_view>();
      if (std::ranges::find(specs, field, &argument_schema::name) == specs.end()) {
        return message::placeholder(key, std::format("lyricist Lua key '{}': undeclared argument '{}'", key, field));
      }
    }
    values.reserve(specs.size());
    for (const auto& spec : specs) {
      auto argument = read_value(spec, table.raw_get<sol::object>(spec.name));
      if (!argument) {
        return message::placeholder(key,
                                    std::format("lyricist Lua key '{}', argument '{}': expected '{}'", key, spec.name, spec.type));
      }
      values.push_back(std::move(*argument));
    }
  }

  return translations_.format(language_, id, values, read_entity_);
}

sol::table lua_catalog::localize(const sol::object& key, const sol::object& args, const sol::this_state state) const {
  const auto localized = format(key, args);
  sol::state_view lua(state);
  auto parts = lua.create_table();
  std::array<char, std::numeric_limits<uint64_t>::digits10 + 1> link_buffer;
  size_t index = 1;
  for (const auto& part : localized.fragments) {
    auto item = lua.create_table_with("text", part.text);
    if (part.style.bold) item["bold"] = true;
    if (part.style.italic) item["italic"] = true;
    if (!part.term.empty()) item["term"] = part.term;
    if (!part.icon.empty()) item["icon"] = part.icon;
    if (part.link) {
      const auto* end = std::to_chars(link_buffer.data(), link_buffer.data() + link_buffer.size(), part.link->id).ptr;
      item["link"] = lua.create_table_with("type", part.link->type, "id", std::string_view(link_buffer.data(), end));
    }
    if (part.number_tone != tone::neutral) {
      item["tone"] = part.number_tone == tone::favorable ? "favorable" : "unfavorable";
    }
    parts[index] = std::move(item);
    ++index;
  }
  auto result = lua.create_table_with("text", localized.plain_text(), "language", localized.language, "fragments", parts);
  if (!localized.error.empty()) result["error"] = localized.error;
  return result;
}

} // namespace devils_engine::lyricist
