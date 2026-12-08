# bindings — карта правки

Два разных target: `devils_engine::bindings_base` (env.cpp, env.h, Lua/sol2 и базовые
утилиты без Nuklear) и `devils_engine::bindings` (nuklear_bindings.cpp + UI integration).
Человеческого README пока нет: читать CMake и эти файлы.

Общие правила — [корневой AGENTS.md](../../AGENTS.md). Подробное устройство —
заголовки и CMakeLists.txt.

## Границы и контракты

- Headless consumers, в частности originator_lua, подключают bindings_base. Не протаскивать
  visage/Nuklear в базовую среду и не замыкать разделённые зависимости обратно.
- На Linux CMake выбирает lua5.4 через pkg-config; headers и runtime должны соответствовать.
  Не ослаблять поиск до произвольной Lua версии без проверки sol2.
- Sol2 set_function: использовать именованные free/member functions вместо нескольких lambda
  одинаковой сигнатуры из одной функции (коллизия metatable __gc и повреждение при lua_close).
- Sandbox не получает filesystem/package.searchers через обычный require; engine module API
  задаёт consumer. Optional параметры binding должны быть trailing.
- Nuklear: `nk_binding(env, ctx)` ставит `env.nk`, функции — методы объекта с этим контекстом
  (регистрация `set_function(name, &nk::method, self)`). Глобального контекста нет; C-коллбеки
  Nuklear (фильтры, plot/combobox getters) остаются static. Привязка живёт дольше вызовов из Lua.
- Ресурсы demiurg в Lua — bindings_base: `resource_bindings.h` (`resource_handle` usertype,
  `request`/`resource`/`find`/`filter` по engine+assets реестрам и `resource_access_scope`, `require`
  модулей) и `lua_script_resource.h` (тип ресурса «текст Lua»). Части ставятся по отдельности:
  world_panels берёт поиск, а require держит свой (одно исполнение в общем окружении, только чтение).
- Не возвращать `sol::as_table(std::initializer_list{...})`: массив списка умирает с `return`,
  Lua читает висячую память. Брать `std::array`/`std::vector`.

## Проверка

Базовые функции — `originator_queue_lua_test`, `originator_config_test`,
`act_call_context_test` по затронутому API; Nuklear — smoke реального visage consumer.
Для data conversion и critical-error boundary есть bindings_data_test.

Собирать из корня: `cmake --build build-release --target <test_target> -j 8`, затем
`ctest --test-dir build-release -R '<test_target>' --output-on-failure`.
Выбирать проверки по изменению; полный прогон всей библиотеки ради правки текста не нужен.

## Технический аудит 2026-11-07

Production API — data_conversion.h в bindings_base: to_lua/from_lua (reflect), tavl_to_lua/
lua_to_tavl (data documents). Raw tables, owned values, strict field/type/sequence checks,
conversion_limits; null sentinel сохраняет optional в arrays, wide uint64 — immutable userdata.
Нет pointer/handle serialization или исполнения Lua text. Подробности — README.md.
install_critical_error_policy ставить после open_libraries до загрузки sandbox/user code.
На КАЖДОЙ host protected-call границе вызывать rethrow_critical_error, даже при valid result
(coroutine.resume может вернуть управление). Это восстанавливает исходный utils::critical_error;
обычные Lua errors остаются catchable. Не регистрировать новые Lua states в обход этой границы.
Проверки: bindings_data_test и originator_queue_lua_test.
