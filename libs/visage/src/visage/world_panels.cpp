#include "world_panels.h"

#include <algorithm>
#include <cmath>
#include <iterator>

#include "devils_engine/bindings/critical_error.h"
#include "devils_engine/bindings/nuklear_bindings.h"
#include "devils_engine/utils/core.h"
#include "devils_engine/utils/log.h"
#include "header.h"

namespace devils_engine {
namespace visage {

namespace {

nk_color panel_colour(const sol::object& value) {
  if (value.get_type() == sol::type::number) {
    const double number = value.as<double>();
    // Отрицательное, дробное или большее 0xffffff число в uint32_t не переводится (или переводится с потерей).
    if (!(number >= 0 && number <= 0xffffff && number == std::floor(number)))
      utils::error{}("visage world panels: colour {} is not an integer 0xRRGGBB", number);
    const auto rgb = uint32_t(number);
    return nk_rgb((rgb >> 16) & 0xff, (rgb >> 8) & 0xff, rgb & 0xff);
  }
  if (value.get_type() == sol::type::table) {
    const sol::table t = value.as<sol::table>();
    const auto byte = [&](const int i, const double fallback) {
      return nk_byte(std::clamp(t.get_or(i, fallback), 0.0, 1.0) * 255.0 + 0.5);
    };
    return nk_rgba(byte(1, 0.0), byte(2, 0.0), byte(3, 0.0), byte(4, 1.0));
  }
  utils::error{}("visage world panels: a colour must be 0xRRGGBB or {{r, g, b, a}}");
}

// ТАБЛИЦА ТОЛЬКО ДЛЯ ЧТЕНИЯ — userdata с исходной таблицей в user value: rawset и setmetatable к ней неприменимы, а
// метатаблица закрыта (__metatable). Вложенная таблица при чтении отдаётся такой же обёрткой; обёртки кэшируются по
// исходной таблице (слабые ключи), поэтому одна таблица — одна обёртка и сравнение == работает.
constexpr const char* read_only_meta = "devils_engine.visage.read_only";
constexpr const char* read_only_cache = "devils_engine.visage.read_only_cache";

void push_read_only(lua_State* L, int index);

int read_only_refused(lua_State* L) {
  return luaL_error(L, "visage world panels: a shared table is read-only (tried to set '%s')", luaL_tolstring(L, 2, nullptr));
}

int read_only_index(lua_State* L) {
  lua_getiuservalue(L, 1, 1);
  lua_pushvalue(L, 2);
  lua_gettable(L, -2);
  push_read_only(L, -1);
  return 1;
}

int read_only_len(lua_State* L) {
  lua_getiuservalue(L, 1, 1);
  lua_len(L, -1);
  return 1;
}

int read_only_next(lua_State* L) {
  lua_settop(L, 2);
  lua_getiuservalue(L, 1, 1);
  lua_pushvalue(L, 2);
  if (lua_next(L, -2) == 0) return 0;
  push_read_only(L, -1);
  lua_remove(L, -2);
  return 2;
}

// Вызываемая таблица (например, nk.button с __call) вызывается как исходная; результаты не оборачиваются, как и у
// любой функции.
int read_only_call(lua_State* L) {
  const int count = lua_gettop(L);
  lua_getiuservalue(L, 1, 1);
  lua_replace(L, 1);
  lua_call(L, count - 1, LUA_MULTRET);
  return lua_gettop(L);
}

int read_only_pairs(lua_State* L) {
  lua_pushcfunction(L, &read_only_next);
  lua_pushvalue(L, 1);
  lua_pushnil(L);
  return 3;
}

void push_read_only(lua_State* L, int index) {
  index = lua_absindex(L, index);
  if (lua_type(L, index) != LUA_TTABLE) {
    lua_pushvalue(L, index);
    return;
  }
  if (luaL_getsubtable(L, LUA_REGISTRYINDEX, read_only_cache) == 0) {
    lua_createtable(L, 0, 1);
    lua_pushliteral(L, "k");
    lua_setfield(L, -2, "__mode");
    lua_setmetatable(L, -2);
  }
  lua_pushvalue(L, index);
  if (lua_rawget(L, -2) == LUA_TUSERDATA) {
    lua_remove(L, -2);
    return;
  }
  lua_pop(L, 1);
  lua_newuserdatauv(L, 0, 1);
  lua_pushvalue(L, index);
  lua_setiuservalue(L, -2, 1);
  if (luaL_newmetatable(L, read_only_meta) != 0) {
    const luaL_Reg methods[] = {{"__index", &read_only_index}, {"__newindex", &read_only_refused},
                                {"__len", &read_only_len}, {"__pairs", &read_only_pairs}, {"__call", &read_only_call},
                                {nullptr, nullptr}};
    luaL_setfuncs(L, methods, 0);
    lua_pushboolean(L, 0);
    lua_setfield(L, -2, "__metatable");
  }
  lua_setmetatable(L, -2);
  lua_pushvalue(L, index);
  lua_pushvalue(L, -2);
  lua_rawset(L, -4);
  lua_remove(L, -2);
}

sol::object run_chunk(sol::state& lua, sol::environment& env, const std::string_view chunk_name, const std::string_view text,
                      const std::string_view what) {
  const auto result = lua.safe_script(text, env, sol::script_pass_on_error, std::string(chunk_name));
  bindings::rethrow_critical_error(lua.lua_state());
  if (!result.valid()) {
    const sol::error error = result;
    utils::error{}("visage world panels: {} '{}' failed to load: {}", what, chunk_name, error.what());
  }
  return result.get_type() == sol::type::none ? sol::make_object(lua, sol::lua_nil) : result.get<sol::object>();
}

} // namespace

world_panels::world_panels(system& shared, const std::span<const world_ui_face> faces, const world_ui_options options,
                           const panel_settings settings)
  : shared_(shared), settings_(settings), batch_(faces, options) {
  env_ = shared_.create_env();
  nk_ = std::make_unique<bindings::nk_binding>(env_, &batch_.context());
  auto nk = nk_->table();
  nk.set_function("push_font", &world_panels::lua_push_font, this);
  nk.set_function("pop_font", &world_panels::lua_pop_font, this);
  nk.set_function("text_box", &world_panels::lua_text_box, this);
  nk.set_function("text_width", &world_panels::lua_text_width, this);
  nk.set_function("font_count", &world_panels::lua_font_count, this);
  env_.set_function("require", &world_panels::lua_require, this);
  // Скрипты видят общее окружение только через обёртку для чтения (см. script_env).
  shared_env_ = read_only(env_);
}

world_panels::~world_panels() noexcept {
  scripts_.clear();
  modules_.clear();
  shared_env_ = sol::object();
  nk_.reset();
  env_ = sol::environment();
}

system& world_panels::shared() noexcept { return shared_; }
sol::state& world_panels::script_state() noexcept { return shared_.script_state(); }
sol::environment& world_panels::script_env() noexcept { return env_; }
world_ui_batch& world_panels::batch() noexcept { return batch_; }
const world_ui_batch& world_panels::batch() const noexcept { return batch_; }

void world_panels::add_module(const std::string_view id, const std::string_view chunk_name, const std::string_view text) {
  for (const auto& module : modules_) {
    if (module.id == id) utils::error{}("visage world panels: module '{}' ({}) is added twice", id, chunk_name);
  }
  modules_.push_back({std::string(id), std::string(chunk_name), std::string(text), sol::object(), false});
}

sol::object world_panels::lua_require(const std::string_view id) {
  const auto found = std::ranges::find(modules_, id, &module_t::id);
  if (found == modules_.end()) utils::error{}("visage world panels: require('{}'): no such module", id);
  const auto index = size_t(found - modules_.begin());
  if (modules_[index].value.valid()) return modules_[index].value;
  if (modules_[index].loading) utils::error{}("visage world panels: require('{}') is cyclic", id);
  auto& lua = shared_.script_state();
  modules_[index].loading = true;
  const auto chunk_name = modules_[index].chunk_name;
  const sol::object returned = run_chunk(lua, env_, chunk_name, modules_[index].text, "module");
  modules_[index].loading = false;
  if (returned.get_type() != sol::type::table)
    utils::error{}("visage world panels: module '{}' ({}) must return a table, got '{}'", id, chunk_name,
                   sol::type_name(lua.lua_state(), returned.get_type()));
  modules_[index].value = read_only(returned);
  return modules_[index].value;
}

sol::object world_panels::read_only(const sol::object& value) {
  lua_State* L = shared_.script_state().lua_state();
  sol::stack::push(L, value);
  push_read_only(L, -1);
  sol::object result(L, -1);
  lua_pop(L, 2);
  return result;
}

world_panels::script_id world_panels::load(const std::string_view chunk_name, const std::string_view text) {
  auto& lua = shared_.script_state();
  sol::environment env(lua, sol::create);
  sol::table fallback = lua.create_table();
  fallback[sol::meta_function::index] = shared_env_;
  env[sol::metatable_key] = fallback;
  // Верхний уровень скрипта (и модулей, которые он берёт require) — под тем же бюджетом, что и draw.
  const sol::object returned = [&] {
    const system::call_scope scope(shared_, settings_.budget, chunk_name);
    return run_chunk(lua, env, chunk_name, text, "script");
  }();
  sol::object draw = returned;
  if (returned.get_type() == sol::type::table) draw = returned.as<sol::table>().raw_get<sol::object>("draw");
  if (draw.get_type() != sol::type::function)
    utils::error{}("visage world panels: script '{}' must return its draw function or a table with draw, got '{}'",
                   chunk_name, sol::type_name(lua.lua_state(), returned.get_type()));
  scripts_.push_back({std::string(chunk_name), env, draw.as<sol::protected_function>()});
  return script_id(scripts_.size() - 1);
}

sol::environment& world_panels::script(const script_id id) {
  if (id >= scripts_.size()) utils::error{}("visage world panels: script {} of {}", id, scripts_.size());
  return scripts_[id].env;
}

bool world_panels::disabled(const script_id id) const {
  if (id >= scripts_.size()) utils::error{}("visage world panels: script {} of {}", id, scripts_.size());
  return scripts_[id].disabled;
}

void world_panels::begin(const std::optional<world_ui_pointer>& pointer) {
  if (window_open_) utils::error{}("visage world panels: begin() inside window '{}'", window_);
  batch_.begin(pointer);
}

bool world_panels::open(const std::string_view window, const glm::vec2 size_px, const world_ui_transform& placement,
                        const script_id id, const bool focused) {
  if (id >= scripts_.size()) utils::error{}("visage world panels: window '{}' uses script {} of {}", window, id, scripts_.size());
  if (window_open_) utils::error{}("visage world panels: window '{}' opened inside '{}'", window, window_);
  if (scripts_[id].disabled) return false;
  window_.assign(window);
  window_open_ = true;
  pushed_fonts_ = 0;
  canvas_ = batch_.begin_window(window, size_px, placement, focused);
  return canvas_.has_value();
}

bool world_panels::close_unopened() {
  if (window_open_) batch_.end_window();
  window_open_ = false;
  canvas_.reset();
  return false;
}

bool world_panels::close(const script_id id, sol::protected_function_result& result) {
  auto& ctx = batch_.context();
  for (; pushed_fonts_ > 0; --pushed_fonts_) nk_style_pop_font(&ctx);
  batch_.end_window();
  window_open_ = false;
  canvas_.reset();
  bindings::rethrow_critical_error(shared_.script_state().lua_state());
  auto& script = scripts_[id];
  if (result.valid()) {
    script.failures = 0;
    return true;
  }
  const sol::error error = result;
  if (settings_.on_error == panel_settings::failure::critical)
    utils::error{}("visage world panel '{}' (script '{}'): draw failed: {}", window_, script.name, error.what());
  ++script.failures;
  utils::warn("visage world panel '{}' (script '{}'): draw failed: {}", window_, script.name, error.what());
  if (settings_.budget.disable_after_failures != 0 && script.failures >= settings_.budget.disable_after_failures) {
    script.disabled = true;
    utils::warn("visage world panels: script '{}' disabled after {} failures in a row", script.name, script.failures);
  }
  return false;
}

void world_panels::lua_push_font(const uint32_t face, const int px) {
  if (!window_open_) utils::error{}("visage world panels: nk.push_font outside a panel window");
  const auto& fonts = batch_.context().stacks.fonts;
  if (fonts.head >= int(std::size(fonts.elements)))
    utils::error{}("visage world panel '{}': nk.push_font past the Nuklear font stack of {}", window_, std::size(fonts.elements));
  nk_style_push_font(&batch_.context(), &batch_.font(std::clamp(px, 1, batch_.max_font_px()), face));
  ++pushed_fonts_;
}

void world_panels::lua_pop_font() {
  if (pushed_fonts_ == 0) utils::error{}("visage world panel '{}': nk.pop_font without nk.push_font", window_);
  nk_style_pop_font(&batch_.context());
  --pushed_fonts_;
}

void world_panels::lua_text_box(const sol::table& rect, const std::string_view value, const int px,
                                const sol::object colour, const sol::object align, const sol::object padding,
                                const sol::object face) {
  if (!canvas_) utils::error{}("visage world panels: nk.text_box outside a panel window");
  auto where = text_align::left;
  if (align.get_type() == sol::type::string) {
    const auto name = align.as<std::string_view>();
    if (name == "centre" || name == "center") where = text_align::centre;
    else if (name == "right") where = text_align::right;
    else if (name != "left") utils::error{}("visage world panel '{}': nk.text_box align '{}'", window_, name);
  }
  const struct nk_rect cell{rect.get_or(1, 0.0f), rect.get_or(2, 0.0f), rect.get_or(3, 0.0f), rect.get_or(4, 0.0f)};
  const float pad = padding.get_type() == sol::type::number ? padding.as<float>() : 4.0f;
  const uint32_t font = face.get_type() == sol::type::number ? face.as<uint32_t>() : 0u;
  const nk_color paint = colour.valid() && colour != sol::nil ? panel_colour(colour) : nk_rgb(255, 255, 255);
  canvas_->text_in(cell, value, px, paint, where, pad, font);
}

float world_panels::lua_text_width(const std::string_view value, const int px, const sol::object face) const {
  if (!canvas_) utils::error{}("visage world panels: nk.text_width outside a panel window");
  return canvas_->text_width(value, px, face.get_type() == sol::type::number ? face.as<uint32_t>() : 0u);
}

uint32_t world_panels::lua_font_count() const { return batch_.face_count(); }

void world_panels::convert(const uint32_t viewport_width, const uint32_t viewport_height) {
  if (window_open_) utils::error{}("visage world panels: convert() inside window '{}'", window_);
  batch_.convert(viewport_width, viewport_height);
}

} // namespace visage
} // namespace devils_engine
