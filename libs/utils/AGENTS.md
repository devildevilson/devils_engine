# utils — карта правки

Низкоуровневая база. Цели `devils_engine::utils` и `devils_engine::thread` сейчас указывают
на одну библиотеку. API — `include/devils_engine/{utils,thread,utf}`.

Общие правила — [корневой AGENTS.md](../../AGENTS.md). Подробное устройство —
[README.md](README.md).

## Границы и контракты

- `serialization.h`, `state_schema.h`, `serialization_sink.h` — общие bytes/schema.
  ECS-проекция остаётся в aesthetics, сетевой state projection — в network. Не копировать codec.
- `atomic_file.h` — same-directory transaction; не заменять проверенную atomic publication на
  запись прямо в destination. `fileio.h` сохраняет отдельную роль обычного I/O: `read`/`read_text`
  возвращают `std::expected<…, read_error>`; не возвращать «пустой вектор = ошибка» — пустой файл годен.
- `root.h` — единственное место абсолютного пути: `root::open(abs)` проверяет корень, `resolve`
  пускает только относительные пути внутри него. Абсолютный путь любой платформы (`/`, `C:`,
  `\\server`), `..` за корень и `:` отвергаются статусом на всех платформах; `\` — разделитель.
- `std::hash` и `std::*_distribution` не годятся для зёрен, идентичностей и канонических байтов: алгоритм у
  каждой стандартной библиотеки свой (MSVC: FNV-1a). Строку хешировать `string_hash` (rapidhash).
- То же с `std::sin/exp/pow/...`: libm меняет последние биты между версиями glibc и у MSVC своя.
  Где результат влияет на мир/симуляцию — `deterministic_math.h` (double: порт musl 1.2.5, побитово
  равен libm musl). Ветки `__FP_FAST_FMA` порта выключены намеренно; нужна сборка без FP contraction
  (`devils_engine::options`). Эталон и сверка — `utils_math_platform_test`, `*_cross_compiler_probe`.
- `simulation_time.h`, `timeline.h` — integer gameplay time; presentation/wall time не источник
  authoritative ticks. Шаги симуляции нумеруются с 1: `simulation_now() == 0` значит «ни одного
  шага ещё не было» (начальное состояние), и ни событие, ни действие не адресует тик 0. `prng.h`/`shared.h` — единые hash/random primitives.
- `chunk_address.h` — адрес большого мира: ключ чанка (int64×3) плюс метры внутри (double).
  `rebase` округляет ВНИЗ (не усечение к нулю), `chunk_offset` считает разность в целых ключах.
  Один адрес на генерацию (`originator::chunk_key` — псевдоним), поток чанков (`gn03::local_frame`),
  физику (`kinesis::world::local/address`). Хеш ключа менять нельзя без проверки потребителей:
  от него зависит порядок обхода `unordered_map` по ключам (в `submarine_coop` — порядок тел).
- `world_surface.h` — прямоугольник в мире (`top_left + across*u + down*v`) и луч → uv с лица. Его
  берут и модель (выбор поста), и `visage` (окно на той же поверхности); UI в utils не тянуть.
- `shared.h` — общий для C++ и GLSL заголовок: `world_ui_transform` и `world_ui_clip_position` считают
  вершину окна в шейдере и прямоугольник окна для выбора на CPU. Менять раскладку записи (64 байта)
  вместе с `visage/world_ui.h`, ресурсами потребителей и `visage_world_ui_test`.
- `geometry.h`, `kd_tree.h`, `grid.h`, `aabb_tree.h`: Vec — template-параметр; point stores и box store
  имеют разные правила попадания. Conservative overlap допускает лишние посещения, не пропуски.
- `thread/mailbox.h`, `spsc_queue.h`, `byte_ring.h`, `payload_channel.h` — разные delivery/ownership
  contracts. Не заменять их общей queue без сохранения overflow и lifetime.
- Размер/выравнивание аллокаторов — контракт. Не оживлять actor_ref/context_stack из exclude.
- `core.h` — только диагностика через error.h; остальные функции требуют явных narrow includes.
  Карта — README.md. Не возвращать umbrella include type_traits/spdlog/print в core.

## Проверка

`utils_contract_test`, `utils_serialization_test`, `utils_general_test`, `utils_root_test`, `thread_general_test`,
`simulation_time_test`, `timeline_test` — выбирать по изменению. После изменения codec/schema
добавить `aesthetics_serialization_test` и соответствующие network checkpoint/digest tests.
Компрессор движка — системный zstd (`compression.h`); второй компрессор общего назначения не
добавлять. CMake перебирает имена zstd-цели: не предполагать единственное имя.

Собирать из корня: `cmake --build build-release --target <test_target> -j 8`, затем
`ctest --test-dir build-release -R '<test_target>' --output-on-failure`.
Выбирать проверки по изменению; полный прогон всей библиотеки ради правки текста не нужен.

## Технический аудит 2026-11-07

Ориентир ресурсов и critical-error policy — в корневом AGENTS.
Исправлены F-01 (pool teardown: drain + join до разрушения членов), F-03 (move переносит
выданные blocks; source пуст), F-08 (variadic min). Регрессии: thread_general_test,
fixed_pool_move_test, utils_contract_test. Destruction требует остановленных producers.
Core разделён на narrow headers с сохранением публичных имён; Lua converter принадлежит
bindings_base. Zpp_bits и glaze в живом коде отсутствуют; named_serializer удалён.
utils::error бросает critical_error; не подавлять этот тип ради успешного продолжения.
