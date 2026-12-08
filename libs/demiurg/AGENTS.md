# demiurg — карта правки

Modules, registry, stable resource handles, staged load/unload. `module_system.h`,
`resource_system.h`, `resource_base.h`, `resource_loader.h`, `resource_manifest.h`,
`resource_path.h` — основные точки чтения; folder/zip — отдельные sources.

Общие правила — [корневой AGENTS.md](../../AGENTS.md). Подробное устройство —
[README.md](README.md).

## Границы и контракты

- Durable handle — system + logical id/hash, не resource pointer. Handle переживает clear/reparse
  того же живого resource_system; сам system обязан жить дольше handle.
- Сырые pointer/view допустимы для немедленного чтения при стабильном registry; не переносить
  их между потоками или через unload/reparse. Общий pointer lifetime не заменяет pin поколения.
- Registry/override порядок определяет identity ресурса до исполнения Lua; не обходить modules
  прямым чтением файлов в production consumers.
- Resource dependencies и external GPU steps gate-ят публикацию usable state.
- Граф зависимостей фиксирован на время загрузки. Цикл завершается `utils::error` с цепочкой
  до изменения очереди. ZIP проверяет размер каждой записи и сумму объявленных распакованных
  байтов при открытии. Потребитель может задать `zip_limits` через `module_system`.
- Грузит владелец реестра: поток ассетов через `resource_loader` или, без потока,
  `synchronous_loader`. Потребители не зовут `load()` в цикле `while (!usable())`, а проверяют
  готовность: `require<T>(id, role)` / `require_usable(res, role)`. Наборы — каталоги
  `directory<T>("dir")` (с `/` на конце или без), не подстрока `filter`.
- При индексации файла отделяется расширение формата: x.lua и x.tavl дают один ID. При чтении
  ссылки точки сохраняются, `/` задаёт корень модуля, остальные пути считаются от каталога владельца.
- Module listing/fingerprint уже реализованы в resource_manifest/modules_listing; новый import-rule
  longest-segment matching, migration и persistent artifact cache — отдельные открытые задачи.
- Lua request/require/find/filter и `lua_script_resource` принадлежат bindings_base
  (`bindings/resource_bindings.h`), не самому demiurg; здесь только видимость `resource_access_scope.h`.

## Проверка

Public headers: `devils_public_headers`; `public_link_demiurg` линкует только
`devils_engine::demiurg` и проверяет его usage requirements без aggregate target.

`demiurg_resource_loader_test`; после resource path/config изменений —
`originator_config_test`, `painter_shader_prepare_test`, `goap_config_test`, `fsm_config_test`.
Проверять staged refusal, dependency gating и stable handle при clear/reparse.

Собирать из корня: `cmake --build build-release --target <test_target> -j 8`, затем
`ctest --test-dir build-release -R '<test_target>' --output-on-failure`.
Выбирать проверки по изменению; полный прогон всей библиотеки ради правки текста не нужен.

## Технический аудит 2026-11-07

F-04/F-05 исправлены: ZIP проверяет byte counts/short read/CRC; listing использует filesystem
extension и проверяет поиск до разыменования. Профили — versioned TAVL (module_profile.h),
единый reader/writer для listing и system, atomic publication. Пути относительны modules root,
порядок modules сохраняется. Legacy JSON мигрирует scripts/convert_module_profile.py; скрытого
fallback нет. Проверка — demiurg_profile_test.
