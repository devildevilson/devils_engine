# Playground common

Общая минимальная оболочка лабораторий. Она должна сокращать механическое дублирование, но не
превращаться в ещё один renderer или универсальное приложение.

Уже есть:

- input-neutral `free_camera` и `camera_motion`, у которой взгляд и движение можно применить по
  отдельности (`look` + `displacement`): позицию во `float` нельзя накапливать миллион кадров — снос
  выходит 0.36 метра за пару часов полёта, поэтому миру больше `float32` нужен свой накопитель в
  `double`, и камера отдаёт мгновенное смещение, а не хранит итог;
- Vulkan reversed-Z infinite projection helper;
- `frame_pacer`: deadline + `sleep_until`, отключаемый для stress-run; пропущенные deadlines не догоняются burst-кадрами;
- небольшой non-interactive `visage_overlay`: общий Lua/Nuklear entry, MSDF font atlas, описание лаборатории и сглаженные FPS/frame time.

Планируемые обязанности:

- создание стандартного laboratory host;
- свободная и фиксированная camera, camera rail;
- pause, single-step, time scale и deterministic seed;
- runtime parameter inspector;
- просмотр render targets и debug overlays;
- CPU/GPU timings;
- screenshot/capture с config/resource/build fingerprints;
- reset и ограниченный headless frame run.

Первый consumer — `PF01_forward_plus`. Новая механика переносится сюда только когда она действительно
является лабораторной оболочкой, а не особенностью renderer feature. Feature manifests, shaders и
project look остаются у своих лабораторий.

## Ресурсы площадок

`render_resources` загружает граф, шейдеры и Lua из реестра `demiurg`. Локальный модуль
идёт перед общим, поэтому площадка может переопределить ресурс с тем же ID. Сессия
держит модули и реестр до уничтожения графа и UI. `visage_overlay` получает Lua по ID и
использует `font_resource` для подготовки атласа и внешнего GPU-перехода. Слоты и дескрипторы
остаются у владельца рендера.

## Headless targets

- `devils_engine::playground_cli`: CLI11 v2.7.2, pinned commit в корневом CMake, и
  `devils_engine/playground/cli.h`. Consumer описывает options непосредственно через CLI11;
  `parse_cli` возвращает optional exit code (help 0 / parse refusal 2) без `std::exit`.
- `devils_engine::playground_generator`: `generator_resources.h`, владелец modules + resource
  registry с безопасным порядком destruction. Consumer сам выбирает modules/generator IDs,
  overrides, tool registration, pipeline либо chain.
- `devils_engine::playground_resources`: `resource_session.h`, упорядоченные модули и реестр для
  TAVL и других текстовых входов площадки. Путь к отдельному файлу из CLI читается через
  файловый источник `demiurg`. `playground_resource_session_contract` проверяет приоритет
  локального архива над общим модулем, чтение после discovery и ID секции TAVL.

Эти targets не зависят от `playground_common`, visage или Vulkan. GN01 и GN05 —
первые два consumer. CLI schema остаётся в executable; общий механизм не задаёт игру, семантику
seed или выбор CPU/device. Для нового option добавлять описание в CLI11, не отдельную строку
ручного help. Тест executable boundary — `common/tests/cli_contract.py`, CTest
`playground_cli_contract`.
