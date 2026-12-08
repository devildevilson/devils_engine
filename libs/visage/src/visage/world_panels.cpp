#include "world_panels.h"

#include <algorithm>
#include <cmath>
#include <iterator>

#include "devils_engine/bindings/critical_error.h"
#include "devils_engine/bindings/lua_script_resource.h"
#include "devils_engine/bindings/nuklear_bindings.h"
#include "devils_engine/bindings/resource_bindings.h"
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

text_align panel_align(const sol::object& align, const std::string_view window, const std::string_view function) {
  if (align.get_type() != sol::type::string) return text_align::left;
  const auto name = align.as<std::string_view>();
  if (name == "centre" || name == "center") return text_align::centre;
  if (name == "right") return text_align::right;
  if (name != "left") utils::error{}("visage world panel '{}': {} align '{}'", window, function, name);
  return text_align::left;
}

float panel_number(const sol::object& value, const float fallback) {
  return value.get_type() == sol::type::number ? value.as<float>() : fallback;
}

nk_color panel_tint(const sol::object& colour) {
  return colour.valid() && colour != sol::nil ? panel_colour(colour) : nk_rgb(255, 255, 255);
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
  // Кнопок мыши у панелей нет: ввод оператора — действия хоста (panel.pressed/down).
  nk["input"] = sol::lua_nil;
  nk["buttons"] = sol::lua_nil;
  sol::table panel = shared_.script_state().create_table();
  panel.set_function("fill", &world_panels::lua_panel_fill, this);
  panel.set_function("stroke", &world_panels::lua_panel_stroke, this);
  panel.set_function("line", &world_panels::lua_panel_line, this);
  panel.set_function("disc", &world_panels::lua_panel_disc, this);
  panel.set_function("text", &world_panels::lua_panel_text, this);
  panel.set_function("text_width", &world_panels::lua_panel_text_width, this);
  panel.set_function("image", &world_panels::lua_panel_image, this);
  panel.set_function("size", &world_panels::lua_panel_size, this);
  panel.set_function("scale", &world_panels::lua_panel_scale, this);
  panel.set_function("pointer", &world_panels::lua_panel_pointer, this);
  panel.set_function("pressed", &world_panels::lua_panel_pressed, this);
  panel.set_function("down", &world_panels::lua_panel_down, this);
  env_["panel"] = panel;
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

void world_panels::use_resources(const demiurg::resource_system* engine_registry,
                                 const demiurg::resource_system* assets_registry,
                                 std::shared_ptr<const demiurg::resource_access_scope> scope) {
  if (!scripts_.empty()) utils::error{}("visage world panels: resources attached after {} scripts loaded", scripts_.size());
  engine_registry_ = engine_registry;
  assets_registry_ = assets_registry;
  scope_ = std::move(scope);
  bindings::install_resource_handle_type(shared_.script_state());
  bindings::install_resource_lookup(env_, engine_registry_, assets_registry_, scope_);
}

void world_panels::name_action(const std::string_view action, const world_ui_button button) {
  if (!scripts_.empty()) utils::error{}("visage world panels: action '{}' named after {} scripts loaded", action, scripts_.size());
  if (action.empty()) utils::error{}("visage world panels: an action with an empty name");
  for (const auto& [name, named] : named_actions_) {
    if (name == action) utils::error{}("visage world panels: action '{}' is named twice", action);
  }
  named_actions_.emplace_back(std::string(action), button);
}

void world_panels::name_face(const uint32_t face, const demiurg::resource_handle& font) {
  if (face >= batch_.face_count()) utils::error{}("visage world panels: font face {} of {} is named", face, batch_.face_count());
  if (font.get() == nullptr) utils::error{}("visage world panels: font face {} is named by an empty handle", face);
  for (const auto& [handle, named] : named_faces_) {
    if (handle.system == font.system && handle.hash == font.hash)
      utils::error{}("visage world panels: font '{}' names faces {} and {}", font.get()->id, named, face);
  }
  named_faces_.emplace_back(font, face);
}

uint32_t world_panels::face_of(const sol::object& face) const {
  if (face.get_type() == sol::type::number) return face.as<uint32_t>();
  if (!face.is<demiurg::resource_handle>()) return 0u;
  const auto font = face.as<demiurg::resource_handle>();
  for (const auto& [handle, named] : named_faces_) {
    if (handle.system == font.system && handle.hash == font.hash) return named;
  }
  auto* resource = font.get();
  utils::error{}("visage world panel '{}': font '{}' is not a face of the panels", window_,
                 resource != nullptr ? std::string_view(resource->id) : std::string_view("<empty handle>"));
}

sol::object world_panels::lua_require(const std::string_view id) {
  auto found = std::ranges::find(modules_, id, &module_t::id);
  if (found == modules_.end()) {
    modules_.push_back({std::string(id), sol::object(), false});
    found = modules_.end() - 1;
  }
  const auto index = size_t(found - modules_.begin());
  if (modules_[index].value.valid()) return modules_[index].value;
  if (modules_[index].loading) utils::error{}("visage world panels: require('{}') is cyclic", id);
  if (engine_registry_ == nullptr && assets_registry_ == nullptr)
    utils::error{}("visage world panels: require('{}') without resources (use_resources)", id);
  const auto handle = bindings::lookup_resource_handle(engine_registry_, assets_registry_, id, scope_);
  if (handle.get() == nullptr) utils::error{}("visage world panels: require('{}'): no such resource", id);
  const auto* script = handle.get<bindings::lua_script_resource>();
  if (script == nullptr) utils::error{}("visage world panels: require('{}'): '{}' is not a Lua script", id, handle.get()->id);
  if (!script->usable()) utils::error{}("visage world panels: require('{}'): the script is not loaded", id);
  auto& lua = shared_.script_state();
  modules_[index].loading = true;
  const auto chunk_name = "@" + std::string(script->id);
  const sol::object returned = run_chunk(lua, env_, chunk_name, script->text, "module");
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

void world_panels::lua_push_font(const sol::object face, const int px) {
  if (!window_open_) utils::error{}("visage world panels: nk.push_font outside a panel window");
  const auto& fonts = batch_.context().stacks.fonts;
  if (fonts.head >= int(std::size(fonts.elements)))
    utils::error{}("visage world panel '{}': nk.push_font past the Nuklear font stack of {}", window_, std::size(fonts.elements));
  nk_style_push_font(&batch_.context(), &batch_.font(std::clamp(px, 1, batch_.max_font_px()), face_of(face)));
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
  const auto where = panel_align(align, window_, "nk.text_box");
  const struct nk_rect cell{rect.get_or(1, 0.0f), rect.get_or(2, 0.0f), rect.get_or(3, 0.0f), rect.get_or(4, 0.0f)};
  canvas_->text_in(cell, value, px, panel_tint(colour), where, panel_number(padding, 4.0f), face_of(face));
}

float world_panels::lua_text_width(const std::string_view value, const int px, const sol::object face) const {
  if (!canvas_) utils::error{}("visage world panels: nk.text_width outside a panel window");
  if (value.empty()) return 0.0f;
  const auto& font = batch_.font(std::clamp(px, 1, batch_.max_font_px()), face_of(face));
  return font.width(font.userdata, font.height, value.data(), int(value.size()));
}

uint32_t world_panels::lua_font_count() const { return batch_.face_count(); }

const world_ui_canvas& world_panels::lua_canvas(const std::string_view function) const {
  if (!canvas_) utils::error{}("visage world panels: panel.{} outside a panel window", function);
  return *canvas_;
}

namespace {

ui_rect panel_rect(const sol::table& rect) {
  return {rect.get_or("x", 0.0f), rect.get_or("y", 0.0f), rect.get_or("w", 0.0f), rect.get_or("h", 0.0f)};
}

}

void world_panels::lua_panel_fill(const sol::table& rect, const sol::object colour, const sol::object radius) {
  lua_canvas("fill").fill(panel_rect(rect), panel_colour(colour), panel_number(radius, 0.0f));
}

void world_panels::lua_panel_stroke(const sol::table& rect, const sol::object colour, const sol::object weight,
                                    const sol::object radius) {
  lua_canvas("stroke").stroke(panel_rect(rect), panel_colour(colour), panel_number(weight, 1.0f), panel_number(radius, 0.0f));
}

void world_panels::lua_panel_line(const float x1, const float y1, const float x2, const float y2, const sol::object colour,
                                  const sol::object weight) {
  lua_canvas("line").line({x1, y1}, {x2, y2}, panel_colour(colour), panel_number(weight, 2.0f));
}

void world_panels::lua_panel_disc(const float x, const float y, const float radius, const sol::object colour) {
  lua_canvas("disc").disc({x, y}, radius, panel_colour(colour));
}

void world_panels::lua_panel_text(const sol::table& rect, const std::string_view value, const float size,
                                  const sol::object colour, const sol::object align, const sol::object padding,
                                  const sol::object face) {
  const auto& canvas = lua_canvas("text");
  canvas.text(panel_rect(rect), value, size, panel_tint(colour), panel_align(align, window_, "panel.text"),
              panel_number(padding, 4.0f), face_of(face));
}

float world_panels::lua_panel_text_width(const std::string_view value, const float size, const sol::object face) const {
  return lua_canvas("text_width").text_width(value, size, face_of(face));
}

void world_panels::lua_panel_image(const sol::table& rect, const uint32_t texture, const sol::object tint) {
  lua_canvas("image").image(panel_rect(rect), texture, panel_tint(tint));
}

std::tuple<float, float> world_panels::lua_panel_size() const {
  const auto size = lua_canvas("size").size();
  return {size.x, size.y};
}

float world_panels::lua_panel_scale() const { return lua_canvas("scale").scale(); }

std::tuple<sol::object, sol::object> world_panels::lua_panel_pointer(sol::this_state lua) const {
  const auto at = lua_canvas("pointer").pointer();
  if (!at) return {sol::make_object(lua, sol::lua_nil), sol::make_object(lua, sol::lua_nil)};
  return {sol::make_object(lua, at->x), sol::make_object(lua, at->y)};
}

int world_panels::action_button(const std::string_view action, const std::string_view function) const {
  for (const auto& [name, button] : named_actions_) {
    if (name == action) return button == world_ui_button::left ? NK_BUTTON_LEFT : NK_BUTTON_RIGHT;
  }
  utils::error{}("visage world panel '{}': panel.{}('{}'), an action the panels do not name", window_, function, action);
}

// Окно без указателя кадра ввода не видит. Прямоугольник переводится в пиксели контекста от границ окна в double
// и только затем во float Nuklear: так же, как скрипт считал его сам через nk.window.get_bounds.
bool world_panels::lua_panel_pressed(const std::string_view action, const sol::object rect) const {
  const auto& canvas = lua_canvas("pressed");
  const auto button = nk_buttons(action_button(action, "pressed"));
  if (!canvas.pointer()) return false;
  const auto& context = batch_.context();
  if (!nk_input_is_mouse_pressed(&context.input, button)) return false;
  if (rect.get_type() == sol::type::lua_nil) return true;
  if (rect.get_type() != sol::type::table)
    utils::error{}("visage world panel '{}': panel.pressed('{}', r) with r of type {}", window_, action,
                   sol::type_name(rect.lua_state(), rect.get_type()));
  const auto area = rect.as<sol::table>();
  const auto bounds = nk_window_get_bounds(&context);
  const double x = area.get_or("x", 0.0), y = area.get_or("y", 0.0), w = area.get_or("w", 0.0), h = area.get_or("h", 0.0);
  const struct nk_rect pixels{float(bounds.x + x * bounds.w), float(bounds.y + y * bounds.h), float(w * bounds.w),
                              float(h * bounds.h)};
  return nk_input_has_mouse_click_down_in_rect(&context.input, button, pixels, nk_true);
}

bool world_panels::lua_panel_down(const std::string_view action) const {
  const auto& canvas = lua_canvas("down");
  const auto button = nk_buttons(action_button(action, "down"));
  if (!canvas.pointer()) return false;
  return nk_input_is_mouse_down(&batch_.context().input, button);
}

void world_panels::convert(const uint32_t viewport_width, const uint32_t viewport_height) {
  if (window_open_) utils::error{}("visage world panels: convert() inside window '{}'", window_);
  batch_.convert(viewport_width, viewport_height);
}

} // namespace visage
} // namespace devils_engine
