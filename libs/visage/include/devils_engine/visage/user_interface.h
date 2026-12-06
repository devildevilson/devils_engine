#ifndef DEVILS_ENGINE_VISAGE_USER_INTERFACE_H
#define DEVILS_ENGINE_VISAGE_USER_INTERFACE_H

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "devils_engine/bindings/lua_header.h"
#include "devils_engine/utils/stack_allocator.h"
#include "budget.h"
#include "render_output.h"
#include "system.h"

struct nk_context;
struct nk_buffer;

namespace devils_engine {
namespace bindings {
class nk_binding;
}
namespace visage {

struct image;
struct font_t;

// Нейтральный снапшот ввода за кадр: главный поток собирает его из своей системы ввода
// (мышь/колесо/текст/клавиши-модификаторы), а user_interface::input раздаёт это в nk_input_*.
// Так Nuklear остаётся целиком внутри visage, а наружу торчит только этот POD.
struct input_snapshot_t {
  float mouse_x = 0.0f, mouse_y = 0.0f;
  bool mouse_left = false, mouse_middle = false, mouse_right = false;
  float scroll_x = 0.0f, scroll_y = 0.0f;

  // utf32-кодпоинты, введённые в этом кадре (текстовый ввод)
  const uint32_t* text = nullptr;
  size_t text_count = 0;

  // состояние клавиш-модификаторов/редактирования в этом кадре (down)
  bool key_shift = false, key_ctrl = false;
  bool key_backspace = false, key_delete = false, key_enter = false, key_tab = false;
  bool key_left = false, key_right = false, key_up = false, key_down = false;
};

struct ui_text_effect {
  float boldness = 0.0f;
  float outline_width = 0.0f;
  uint32_t outline_color = 0; // R8G8B8A8
  float softness = 0.0f;
};

// МОДУЛЬ ИНТЕРФЕЙСА ПОЛЬЗОВАТЕЛЯ: свой nk_context и своё окружение в стейте system, Lua-entry каждый
// кадр сам создаёт окна (nk.begin ... nk.fin). Ошибка Lua — предупреждение и пропуск кадра, после
// disable_after_failures подряд модуль выключается; превышение бюджета — utils::error.
class user_interface {
public:
  explicit user_interface(system& shared);
  ~user_interface() noexcept;
  user_interface(const user_interface&) = delete;
  user_interface& operator=(const user_interface&) = delete;

  system& shared() noexcept;
  void set_entry_point(const sol::object& value);
  void set_budgets(const budget_config& value) noexcept;
  const budget_config& budgets() const noexcept;
  bool disabled() const noexcept;

  // Порядок за кадр: input() -> update() -> convert(). input раздаёт ввод в nk,
  // update гоняет lua entry (строит UI), convert гонит nk_convert в host-буферы ниже.
  // update передаёт в lua-entry: (time, timestamp, rng_state). time — длительность кадра;
  // timestamp — монотонная метка времени (для фиксации начала UI-анимаций); rng_state — сид
  // псевдослучайности (заворачивается в bindings::rng_state; хост продвигает его свой prng каждый кадр).
  void input(const input_snapshot_t& in);
  void set_env_number(const std::string& name, double value);
  bool update(const size_t time, const size_t timestamp, const uint64_t rng_state);
  bool convert();

  // Стейт общий (system), окружение — этого модуля. Хост регистрирует в нём свои функции (звук, мир),
  // visage при этом остаётся чисто UI.
  sol::state& script_state() noexcept;
  sol::environment& script_env() noexcept;

  // Результат последнего convert(): сырые байты вершин, 16-бит индексы и список draw-команд.
  std::span<const uint8_t> vertices() const noexcept;
  std::span<const uint8_t> indices() const noexcept;
  std::span<const gui_draw_command_t> commands() const noexcept;

  // Use within one frame. The base font and atlas must outlive draw command conversion.
  void push_font(const font_t* base, float size, const ui_text_effect& effect = {});
  void pop_font();

  nk_context* ctx_native() const noexcept;
  nk_buffer* cmds_native() const noexcept;

private:
  // Lua-биндинги nk: регистрация — в конструкторе, реализация — методами (не лямбдами: одинаковые
  // сигнатуры лямбд одной функции делят метатаблицу __gc в sol2).
  void lua_push_font(const sol::object arg);
  void lua_style_default();
  void lua_style_from_table(const sol::table& colors);
  void lua_image(const visage::image& img, sol::optional<uint32_t> placement_flags, sol::optional<sol::table> color);
  void lua_image_gradient(sol::table t);
  void lua_image_mix(sol::table t);

  void discard_frame() noexcept;
  void register_failure(std::string_view reason);

  system& shared_;
  sol::environment env;
  std::unique_ptr<nk_context> ctx;
  // отдельный буфер draw-команд для nk_convert (НЕ ctx->memory: convert читает UI-команды
  // из ctx и пишет draw-команды сюда — это должны быть разные буферы)
  std::unique_ptr<nk_buffer> cmds;
  std::unique_ptr<bindings::nk_binding> nk_;

  sol::function entry;

  // host-буферы вывода: заполняются в convert(), читаются через аксессоры выше
  std::vector<uint8_t> vertices_;
  std::vector<uint8_t> indices_;
  std::vector<gui_draw_command_t> commands_;

  // CPU-скретч под SDF-эффекты текста (push_font пишет сюда struct, nk_handle.id = offset).
  // Очищается в начале каждого update; offset 0 = дефолтный эффект (без жирности/контура).
  utils::stack_allocator effect_arena;
  // стек userdata для баланса push_font/pop_font (у nuklear нет стека userdata, как у font)
  std::vector<int> userdata_stack;

  budget_config budgets_;
  uint32_t consecutive_failures_ = 0;
  bool disabled_ = false;
};

} // namespace visage
} // namespace devils_engine

#endif
