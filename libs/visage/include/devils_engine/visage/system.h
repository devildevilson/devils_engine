#ifndef DEVILS_ENGINE_VISAGE_SYSTEM_H
#define DEVILS_ENGINE_VISAGE_SYSTEM_H

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "devils_engine/bindings/lua_header.h"
#include "budget.h"

struct nk_user_font;

namespace devils_engine {
namespace visage {

struct font_t;

// ОБЩЕЕ СОСТОЯНИЕ visage: один Lua-стейт, базовые функции окружений, шрифт по умолчанию и кэш его
// размеров, бюджет одного вызова скрипта. Само по себе ничего не рисует. Рисуют модули, у каждого
// свой nk_context и своё окружение в этом стейте:
//   user_interface (user_interface.h) — интерфейс пользователя, скрипт сам создаёт окна;
//   world_panels (world_panels.h) — панели в игровом мире, окно панели открывает модуль.
// Модули держат ссылку на system: system живёт дольше всех своих модулей. Всё — на одном потоке.
class system {
public:
  using clock_t = std::chrono::steady_clock;

  explicit system(const font_t* default_font);
  ~system() noexcept;
  system(const system&) = delete;
  system& operator=(const system&) = delete;

  // Хост регистрирует в стейте свои usertype'ы; функции кладёт в окружение нужного модуля.
  sol::state& script_state() noexcept;
  // Новое окружение с базовыми функциями (bindings::create_env + basic_functions). Окружения модулей
  // не видят глобалов друг друга.
  sol::environment create_env();

  // Шрифт по умолчанию может отсутствовать (nullptr): world_panels берут шрифты из своего world_ui_batch,
  // а user_interface без шрифта по умолчанию не создаётся.
  const font_t* default_font() const noexcept;
  // nk_user_font шрифта base (nullptr — шрифт по умолчанию) высотой height. Нет ни того, ни другого — utils::error. MSDF масштабируется в
  // шейдере, поэтому варианты делят атлас и глифы базового шрифта и отличаются только height. Кэш
  // живёт, пока жива system: nk держит указатели на варианты в стеке стиля и в командах.
  nk_user_font* sized_font(const font_t* base, float height);

  // Бюджет одного вызова в Lua: модуль открывает область вокруг каждого своего вызова. Превышение
  // числа инструкций или времени — utils::error с владельцем и местом в скрипте. Области не
  // вкладываются. Нулевые пределы отключают проверку.
  class call_scope {
  public:
    call_scope(system& owner, const budget_config& budget, std::string_view who);
    ~call_scope() noexcept;
    call_scope(const call_scope&) = delete;
    call_scope& operator=(const call_scope&) = delete;

  private:
    system& owner_;
  };

private:
  static void lua_hook(lua_State* state, lua_Debug* debug);

  sol::state lua;
  const font_t* default_font_;
  std::vector<std::tuple<const font_t*, float, std::unique_ptr<nk_user_font>>> sized_fonts_;

  // Текущий вызов (call_scope).
  bool calling_ = false;
  budget_config budget_;
  std::string who_;
  clock_t::time_point call_started_ = clock_t::now();
  uint64_t instruction_counter_ = 0;
  uint32_t hook_interval_ = 10000;
};

} // namespace visage
} // namespace devils_engine

#endif
