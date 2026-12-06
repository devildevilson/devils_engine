#ifndef DEVILS_ENGINE_VISAGE_WORLD_PANELS_H
#define DEVILS_ENGINE_VISAGE_WORLD_PANELS_H

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "devils_engine/bindings/lua_header.h"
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
// окружение, а запись в общую таблицу (nk.button = …, kit.rows[1].h = …, cabin.x = …) — ошибка Lua.
//
// В окружении панелей: require(id) модулей хоста (add_module), nk из bindings (виджеты, nk.canvas, nk.input,
// nk.window.get_bounds) плюс
//   nk.push_font(face, px) / nk.pop_font() — шрифт пакета по номеру и размеру в пикселях;
//   nk.text_box({x, y, w, h}, text, px, colour, align, padding, face) — строка, вписанная в ячейку
//     (размер не больше px, заглавные по центру высоты); align "left" | "centre" | "right";
//   nk.text_width(text, px, face) — ширина строки шрифтом пакета размера px, до вписывания;
//   nk.font_count().
// Координаты — пиксели контекста; прямоугольник окна даёт nk.window.get_bounds(). Цвет — 0xRRGGBB
// или {r, g, b, a} в 0..1.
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
  // read_only, модули (add_module) исполняются в нём самом.
  sol::environment& script_env() noexcept;
  // Обёртка таблицы только для чтения на всех уровнях: вложенная таблица читается такой же обёрткой, # и pairs/ipairs
  // работают, вызываемая таблица (__call, как nk.button) вызывается, запись — ошибка Lua, rawset и setmetatable неприменимы (это userdata), getmetatable даёт false. Одна
  // таблица — одна обёртка. Не таблица возвращается как есть. Хост оборачивает так таблицы, которые отдаёт скриптам
  // своими функциями (общие таблицы окружения обёрнуты уже).
  sol::object read_only(const sol::object& value);

  // Общий код панелей (например, набор элементов kit), доступный скриптам как require(id). Модуль исполняется
  // в script_env() один раз, при первом require, и возвращает таблицу; require отдаёт её read_only, повторный
  // require — ту же обёртку. Повторный id здесь, неизвестный id, цикл require, ошибка исполнения или не таблица —
  // utils::error.
  void add_module(std::string_view id, std::string_view chunk_name, std::string_view text);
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
    std::string chunk_name;
    std::string text;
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

  void lua_push_font(uint32_t face, int px);
  void lua_pop_font();
  void lua_text_box(const sol::table& rect, std::string_view value, int px, sol::object colour, sol::object align,
                    sol::object padding, sol::object face);
  float lua_text_width(std::string_view value, int px, sol::object face) const;
  uint32_t lua_font_count() const;
  sol::object lua_require(std::string_view id);

  system& shared_;
  panel_settings settings_;
  world_ui_batch batch_;
  sol::environment env_;
  sol::object shared_env_; // read_only(env_): запасное окружение скриптов.
  std::unique_ptr<bindings::nk_binding> nk_;
  std::vector<module_t> modules_;
  std::vector<script_state_t> scripts_;
  std::optional<world_ui_canvas> canvas_;
  std::string window_;
  bool window_open_ = false;
  int pushed_fonts_ = 0;
};

} // namespace visage
} // namespace devils_engine

#endif
