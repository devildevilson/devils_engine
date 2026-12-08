#ifndef DEVILS_ENGINE_VISAGE_WORLD_PANELS_H
#define DEVILS_ENGINE_VISAGE_WORLD_PANELS_H

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "devils_engine/bindings/lua_header.h"
#include "devils_engine/demiurg/resource_access_scope.h"
#include "devils_engine/demiurg/resource_system.h"
#include "budget.h"
#include "system.h"
#include "world_ui.h"

namespace devils_engine {
namespace bindings {
class nk_binding;
}
namespace visage {

struct panel_settings {
  // Что делать с ошибкой Lua в draw панели. critical — utils::error с окном, скриптом и причиной;
  // skip — предупреждение, кадр панели пропущен, после budget.disable_after_failures ошибок подряд
  // скрипт выключается (его окна больше не открываются).
  enum class failure : uint8_t { critical, skip };
  failure on_error = failure::critical;
  // Пределы одного вызова draw и одной загрузки скрипта (верхний уровень вместе с модулями, которые он берёт
  // require): lua_instruction_limit и lua_wall_time_us. Превышение — всегда utils::error.
  budget_config budget{.lua_instruction_limit = 200000, .lua_wall_time_us = 0};
};

// МОДУЛЬ ПАНЕЛЕЙ В ИГРОВОМ МИРЕ: экраны постов, табло, подписи. Окно панели открывает модуль (скрипт
// окон не создаёт), размещение — поверхность в мире или экран (world_ui_transform). Все окна кадра
// проходят один nk_convert world_ui_batch, вершины несут номер окна.
//
// Скрипт панели возвращает функцию draw(...) (`return draw` или `return {draw = draw}`) — immediate-режим Nuklear: аргументы задаёт хост
// (например, вид лодки, таблица оператора и словарь команд). Ввод оператора (world_ui_pointer) видит
// только панель в фокусе (одна в кадре, место в кадре любое); у остальных nk.button никогда не нажимается.
//
// Общее окружение скрипт видит только для чтения на всех уровнях (read_only): свои глобалы он пишет в собственное
// окружение, а запись в общую таблицу (nk.button = …, style.rows[1].h = …, cabin.x = …) — ошибка Lua.
//
// РЕСУРСЫ — через demiurg (use_resources): request/resource, find, filter из bindings::install_resource_lookup и
// require(id) — модуль lua_script_resource. Модуль исполняется в общем окружении один раз, при первом require, и
// возвращает таблицу; require отдаёт её read_only, повторный — ту же обёртку. Неизвестный id, не скрипт, скрипт без
// загруженного текста, цикл require, ошибка исполнения или не таблица — utils::error.
// Шрифт (face) — хендл шрифта, названного хостом (name_face), или номер в пакете; nil — шрифт 0.
//
// В окружении панелей nk из bindings (виджеты, nk.canvas, nk.window.get_bounds) без nk.input и nk.buttons: кнопок мыши
// скрипты не видят, ввод оператора они читают ДЕЙСТВИЯМИ (panel.pressed, panel.down), плюс
//   nk.push_font(face, px) / nk.pop_font() — шрифт пакета и размер в пикселях;
//   nk.text_box({x, y, w, h}, text, px, colour, align, padding, face) — строка, вписанная в ячейку
//     (размер не больше px, заглавные по центру высоты); align "left" | "centre" | "right";
//   nk.text_width(text, px, face) — ширина строки шрифтом пакета размера px, до вписывания;
//   nk.font_count().
// Координаты nk — пиксели контекста; прямоугольник окна даёт nk.window.get_bounds(). Цвет — 0xRRGGBB
// или {r, g, b, a} в 0..1.
//
// ХОЛСТ В ДОЛЯХ ОКНА — таблица panel, тот же world_ui_canvas, которым рисует C++. Прямоугольник — {x =, y =, w =, h =}
// в долях окна; размеры в пикселях (радиус, толщина, кегль, отступ) заданы для окна высотой
// world_ui_options::reference_height и масштабируются под настоящее (panel.scale()):
//   panel.fill(r, colour [, radius]) — обрезается краями окна; panel.stroke(r, colour [, weight [, radius]]);
//   panel.line(x1, y1, x2, y2, colour [, weight]); panel.disc(x, y, radius, colour);
//   panel.text(r, text, size [, colour [, align [, padding [, face]]]]) — вписанная строка, как nk.text_box;
//   panel.text_width(text, size [, face]) — ширина в масштабе холста; panel.image(r, texture [, tint]);
//   panel.size() — ширина и высота окна в пикселях; panel.scale();
//   panel.pointer() — указатель оператора в долях окна (x, y) или nil, если окно его не получило;
//   panel.pressed(action [, r]) — действие нажато в этом кадре (и, с r, нажатие началось внутри r);
//   panel.down(action) — действие зажато. Действие — имя, которое хост связал с кнопкой указателя (name_action);
//   окно без указателя кадра действий не видит (false).
// Вне окна панели вызов panel и действие, которого хост не называл, — критическая ошибка.
class world_panels {
public:
  using script_id = uint32_t;

  world_panels(system& shared, std::span<const world_ui_face> faces, world_ui_options options, panel_settings settings);
  ~world_panels() noexcept;
  world_panels(const world_panels&) = delete;
  world_panels& operator=(const world_panels&) = delete;

  system& shared() noexcept;
  sol::state& script_state() noexcept;
  // Общее окружение панелей: хост кладёт сюда свои функции и общие таблицы до load. Скрипты видят его через
  // read_only, модули (require) исполняются в нём самом.
  sol::environment& script_env() noexcept;
  // Обёртка таблицы только для чтения на всех уровнях: вложенная таблица читается такой же обёрткой, # и pairs/ipairs
  // работают, вызываемая таблица (__call, как nk.button) вызывается, запись — ошибка Lua, rawset и setmetatable неприменимы (это userdata), getmetatable даёт false. Одна
  // таблица — одна обёртка. Не таблица возвращается как есть. Хост оборачивает так таблицы, которые отдаёт скриптам
  // своими функциями (общие таблицы окружения обёрнуты уже).
  sol::object read_only(const sol::object& value);

  // Реестры, из которых скрипты берут ресурсы (request/find/filter) и модули (require); вызывается до load. Реестры и
  // scope живут дольше панелей. Без вызова у скриптов нет ни request, ни require.
  void use_resources(const demiurg::resource_system* engine_registry, const demiurg::resource_system* assets_registry,
                     std::shared_ptr<const demiurg::resource_access_scope> scope = {});
  // Хендл шрифта, которым скрипты выбирают шрифт face пакета. Один хендл — один шрифт; face вне пакета — utils::error.
  void name_face(uint32_t face, const demiurg::resource_handle& font);
  // Действие скриптов (panel.pressed/down) — кнопка указателя кадра (world_ui_pointer::left/right). Хост называет
  // действия до load; повторное имя — utils::error. Что нажимает кнопку указателя, решает хост (своё действие ввода).
  void name_action(std::string_view action, world_ui_button button);
  // Исполняет текст под бюджетом panel_settings в собственном окружении скрипта, недостающие имена берутся из
  // read_only(script_env()).
  // Скрипт возвращает функцию draw или таблицу с полем draw; иначе, как и при ошибке исполнения, — utils::error.
  script_id load(std::string_view chunk_name, std::string_view text);
  sol::environment& script(script_id id);
  bool disabled(script_id id) const;

  // Начало кадра. pointer — ввод оператора панели в фокусе, в пикселях её окна.
  void begin(const std::optional<world_ui_pointer>& pointer);
  // Открывает окно панели, вызывает draw скрипта с args и закрывает окно. focused — окно получает
  // указатель кадра (одно окно кадра, см. world_ui_batch::begin_window). false — окно не открылось
  // или скрипт выключен; при политике skip — ещё и ошибка в этом кадре.
  template <typename... Args>
  bool draw(const std::string_view window, const glm::vec2 size_px, const world_ui_transform& placement,
            const script_id id, const bool focused, Args&&... args) {
    if (!open(window, size_px, placement, id, focused)) return close_unopened();
    auto result = [&] {
      const system::call_scope scope(shared_, settings_.budget, scripts_[id].name);
      return scripts_[id].draw(std::forward<Args>(args)...);
    }();
    return close(id, result);
  }
  void convert(uint32_t viewport_width, uint32_t viewport_height);

  world_ui_batch& batch() noexcept;
  const world_ui_batch& batch() const noexcept;

private:
  struct module_t {
    std::string id;
    sol::object value; // Прокси после первого require.
    bool loading = false;
  };

  struct script_state_t {
    std::string name;
    sol::environment env;
    sol::protected_function draw;
    uint32_t failures = 0;
    bool disabled = false;
  };

  bool open(std::string_view window, glm::vec2 size_px, const world_ui_transform& placement, script_id id, bool focused);
  bool close_unopened();
  bool close(script_id id, sol::protected_function_result& result);

  void lua_push_font(sol::object face, int px);
  void lua_pop_font();
  void lua_text_box(const sol::table& rect, std::string_view value, int px, sol::object colour, sol::object align,
                    sol::object padding, sol::object face);
  float lua_text_width(std::string_view value, int px, sol::object face) const;
  const world_ui_canvas& lua_canvas(std::string_view function) const;
  void lua_panel_fill(const sol::table& rect, sol::object colour, sol::object radius);
  void lua_panel_stroke(const sol::table& rect, sol::object colour, sol::object weight, sol::object radius);
  void lua_panel_line(float x1, float y1, float x2, float y2, sol::object colour, sol::object weight);
  void lua_panel_disc(float x, float y, float radius, sol::object colour);
  void lua_panel_text(const sol::table& rect, std::string_view value, float size, sol::object colour, sol::object align,
                      sol::object padding, sol::object face);
  float lua_panel_text_width(std::string_view value, float size, sol::object face) const;
  void lua_panel_image(const sol::table& rect, uint32_t texture, sol::object tint);
  std::tuple<float, float> lua_panel_size() const;
  float lua_panel_scale() const;
  std::tuple<sol::object, sol::object> lua_panel_pointer(sol::this_state lua) const;
  bool lua_panel_pressed(std::string_view action, sol::object rect) const;
  bool lua_panel_down(std::string_view action) const;
  int action_button(std::string_view action, std::string_view function) const;
  uint32_t lua_font_count() const;
  uint32_t face_of(const sol::object& face) const;
  sol::object lua_require(std::string_view id);

  system& shared_;
  panel_settings settings_;
  world_ui_batch batch_;
  sol::environment env_;
  sol::object shared_env_; // read_only(env_): запасное окружение скриптов.
  std::unique_ptr<bindings::nk_binding> nk_;
  std::vector<module_t> modules_;
  const demiurg::resource_system* engine_registry_ = nullptr;
  const demiurg::resource_system* assets_registry_ = nullptr;
  std::shared_ptr<const demiurg::resource_access_scope> scope_;
  std::vector<std::pair<demiurg::resource_handle, uint32_t>> named_faces_;
  std::vector<std::pair<std::string, world_ui_button>> named_actions_;
  std::vector<script_state_t> scripts_;
  std::optional<world_ui_canvas> canvas_;
  std::string window_;
  bool window_open_ = false;
  int pushed_fonts_ = 0;
};

} // namespace visage
} // namespace devils_engine

#endif
