#ifndef DEVILS_ENGINE_BINDINGS_RESOURCE_BINDINGS_H
#define DEVILS_ENGINE_BINDINGS_RESOURCE_BINDINGS_H

#include "devils_engine/bindings/critical_error.h"

#include <algorithm>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <devils_engine/bindings/lua_header.h>
#include <devils_engine/demiurg/resource_system.h>
#include <devils_engine/bindings/lua_script_resource.h>
#include <devils_engine/demiurg/resource_access_scope.h>
#include <devils_engine/utils/core.h>
#include <devils_engine/utils/safe_handle.h>
#include <lua.hpp>

namespace devils_engine {
namespace bindings {

inline demiurg::resource_handle lookup_resource_handle(
  const demiurg::resource_system* engine_registry,
  const demiurg::resource_system* assets_registry,
  const std::string_view id,
  const std::shared_ptr<const demiurg::resource_access_scope>& scope = {}) {
  if (engine_registry != nullptr) {
    const auto h = engine_registry->handle(id);
    if (h.get() != nullptr && demiurg::resource_is_visible(scope, h)) {
      return h;
    }
  }

  if (assets_registry != nullptr) {
    const auto h = assets_registry->handle(id);
    if (h.get() != nullptr && demiurg::resource_is_visible(scope, h)) {
      return h;
    }
  }

  return {};
}

// Lua получает ID ресурса, а не путь к файлу: demiurg уже снял расширение с имени файла, и
// `fonts/abc.def.ttf` на диске — это id `fonts/abc.def`. Lua API принимает канонический ID
// без контекста ссылающегося документа, поэтому поиск использует строку целиком.

inline void append_find_handles(
  sol::table& out,
  int& index,
  const demiurg::resource_system* const reg,
  const std::string_view prefix,
  const std::shared_ptr<const demiurg::resource_access_scope>& scope) {
  if (reg == nullptr) {
    return;
  }
  const auto view = reg->find(prefix);
  for (auto* res : view) {
    if (res == nullptr) {
      continue;
    }
    const auto handle = reg->handle(res->id);
    if (demiurg::resource_is_visible(scope, handle)) {
      out[++index] = handle;
    }
  }
}

inline void append_filter_handles(
  sol::table& out,
  int& index,
  const demiurg::resource_system* const reg,
  const std::string_view filter,
  const std::shared_ptr<const demiurg::resource_access_scope>& scope) {
  if (reg == nullptr) {
    return;
  }
  std::vector<demiurg::resource_interface*> resources;
  reg->filter<demiurg::resource_interface>(filter, resources);
  for (auto* res : resources) {
    if (res == nullptr) {
      continue;
    }
    const auto handle = reg->handle(res->id);
    if (demiurg::resource_is_visible(scope, handle)) {
      out[++index] = handle;
    }
  }
}

// Методы resource_handle для Lua — именованные функции (не лямбды: у state/final_state/top_state одна
// сигнатура, и лямбды одной функции делили бы метатаблицу __gc в sol2).
struct resource_handle_lua {
  static bool valid(const demiurg::resource_handle& h) {
    return h.get() != nullptr;
  }
  static sol::object id(sol::this_state s, const demiurg::resource_handle& h) {
    auto* res = h.get();
    return res == nullptr ? sol::object(sol::nil) : sol::make_object(s, std::string(res->id));
  }
  static uint64_t hash(const demiurg::resource_handle& h) {
    return h.hash;
  }
  static sol::object state(sol::this_state s, const demiurg::resource_handle& h) {
    auto* res = h.get();
    return res == nullptr ? sol::object(sol::nil) : sol::make_object(s, res->state());
  }
  static bool usable(const demiurg::resource_handle& h) {
    auto* res = h.get();
    return res != nullptr && res->usable();
  }
  static sol::object final_state(sol::this_state s, const demiurg::resource_handle& h) {
    auto* res = h.get();
    return res == nullptr ? sol::object(sol::nil) : sol::make_object(s, res->final_state());
  }
  static sol::object top_state(sol::this_state s, const demiurg::resource_handle& h) {
    auto* res = h.get();
    return res == nullptr ? sol::object(sol::nil) : sol::make_object(s, res->top_state());
  }
};

// Тип resource_handle в Lua. Ставится один раз на sol::state; повтор заменяет ту же метатаблицу.
inline void install_resource_handle_type(sol::state& lua) {
  lua.new_usertype<demiurg::resource_handle>("resource_handle", sol::no_constructor,
                                             "valid", &resource_handle_lua::valid,
                                             "id", &resource_handle_lua::id,
                                             "hash", &resource_handle_lua::hash,
                                             "state", &resource_handle_lua::state,
                                             "usable", &resource_handle_lua::usable,
                                             "final_state", &resource_handle_lua::final_state,
                                             "top_state", &resource_handle_lua::top_state);
}

// Реализация биндингов — именованные методы, регистрация отдельно. Не лямбды: одинаковые сигнатуры
// лямбд одной функции делят метатаблицу __gc в sol2.
struct resource_lookup_lua {
  const demiurg::resource_system* engine_registry = nullptr;
  const demiurg::resource_system* assets_registry = nullptr;
  std::shared_ptr<const demiurg::resource_access_scope> scope;

  sol::object resource(sol::this_state s, const std::string& id) const {
    if (id.empty()) {
      return sol::nil;
    }
    const auto h = lookup_resource_handle(engine_registry, assets_registry, id, scope);
    if (h.get() == nullptr) {
      return sol::nil;
    }
    return sol::make_object(s, h);
  }
  sol::table find(sol::this_state s, const std::string& prefix) const {
    sol::state_view lua_view(s);
    sol::table out = lua_view.create_table();
    if (prefix.empty()) {
      return out;
    }
    int index = 0;
    append_find_handles(out, index, engine_registry, prefix, scope);
    append_find_handles(out, index, assets_registry, prefix, scope);
    return out;
  }
  sol::table filter(sol::this_state s, const std::string& text) const {
    sol::state_view lua_view(s);
    sol::table out = lua_view.create_table();
    if (text.empty()) {
      return out;
    }
    int index = 0;
    append_filter_handles(out, index, engine_registry, text, scope);
    append_filter_handles(out, index, assets_registry, text, scope);
    return out;
  }
};

// Поиск без загрузки: resource(id) и его синоним request(id) — хендл или nil, find(prefix) и filter(text) —
// списки хендлов. Тип resource_handle ставит install_resource_handle_type.
inline void install_resource_lookup(
  sol::environment env,
  const demiurg::resource_system* engine_registry,
  const demiurg::resource_system* assets_registry,
  std::shared_ptr<const demiurg::resource_access_scope> scope = {}) {
  const resource_lookup_lua impl{engine_registry, assets_registry, std::move(scope)};
  env.set_function("resource", &resource_lookup_lua::resource, impl);
  env.set_function("request", &resource_lookup_lua::resource, impl); // compatibility alias; this function never loads.
  env.set_function("find", &resource_lookup_lua::find, impl);
  env.set_function("filter", &resource_lookup_lua::filter, impl);
}

// require(id): исполняет lua_script_resource в env один раз и кэширует результат.
struct resource_require_lua {
  resource_lookup_lua lookup;
  sol::environment env;
  sol::table require_cache;

  sol::object require(sol::this_state s, const std::string& id) {
    sol::state_view lua_view(s);
    const std::string& abs_id = id;
    if (abs_id.empty()) {
      luaL_error(s, "require('%s') failed: empty demiurg resource id", id.c_str());
      return sol::nil;
    }

    sol::object cached = require_cache[abs_id];
    if (cached.valid() && cached != sol::nil) {
      return cached;
    }

    const auto h = lookup_resource_handle(lookup.engine_registry, lookup.assets_registry, abs_id, lookup.scope);
    auto* base = h.get();
    if (base == nullptr) {
      luaL_error(s, "require('%s') failed: demiurg resource '%s' was not found", id.c_str(), abs_id.c_str());
      return sol::nil;
    }

    auto* script = h.get<lua_script_resource>();
    if (script == nullptr) {
      const std::string resource_id(base->id);
      luaL_error(s, "require('%s') failed: resource '%s' is not a lua script", id.c_str(), resource_id.c_str());
      return sol::nil;
    }

    if (!script->usable()) {
      luaL_error(s, "require('%s') failed: script '%s' is allowed but not loaded", id.c_str(), abs_id.c_str());
      return sol::nil;
    }
    require_cache[abs_id] = true;

    const std::string script_id(script->id);
    const std::string chunk_name = "@" + script_id;
    auto ret = lua_view.safe_script(script->text, env, sol::script_pass_on_error, chunk_name);
    try {
      bindings::rethrow_critical_error(lua_view.lua_state());
    } catch (const utils::critical_error&) {
      require_cache[abs_id] = sol::nil;
      throw;
    }
    if (!ret.valid()) {
      require_cache[abs_id] = sol::nil;
      const sol::error err = ret;
      luaL_error(s, "require('%s') failed while loading lua module '%s': %s", id.c_str(), script_id.c_str(), err.what());
      return sol::nil;
    }

    sol::object result = ret.return_count() > 0 ? ret.get<sol::object>() : sol::make_object(lua_view, true);
    if (!result.valid() || result == sol::nil) {
      result = sol::make_object(lua_view, true);
    }
    require_cache[abs_id] = result;
    return result;
  }
};

// Весь API ресурсов хоста: тип resource_handle, поиск и require.
inline void install_resource_lua_bindings(
  sol::state& lua,
  sol::environment env,
  const demiurg::resource_system* engine_registry,
  const demiurg::resource_system* assets_registry,
  std::shared_ptr<const demiurg::resource_access_scope> scope = {}) {
  install_resource_handle_type(lua);
  install_resource_lookup(env, engine_registry, assets_registry, scope);
  const resource_require_lua impl{{engine_registry, assets_registry, std::move(scope)}, env, lua.create_table()};
  env.set_function("require", &resource_require_lua::require, impl);
}

} // namespace bindings
} // namespace devils_engine

#endif
