# libs/visage

`libs/visage` - UI-система движка на базе Nuklear. Идея подпроекта: описывать интерфейс через Lua-скрипты, выполнять их в отдельной UI-песочнице и отдавать результат в рендер как простой набор вершин, индексов и draw-команд.

Lua-биндинги к Nuklear живут в `libs/bindings`. Отдельного README для `bindings` пока нет: для текущего дизайна это вспомогательный слой, который экспортирует безопасное Lua-окружение, базовые utility-функции и таблицу `nk`.

## Граница Ответственности

`visage` отвечает за:

- Lua state и sandbox environment для UI;
- Nuklear context;
- обработку снапшота пользовательского ввода;
- вызов Lua entry-point каждый кадр;
- конвертацию Nuklear-команд в POD-буферы для рендера;
- шрифты, MSDF-атласы и связь `font -> texture_id`;
- базовую стилизацию и SDF-эффекты текста;
- вывод отладочной информации движка, если host передает ее в Lua.

`visage` не должен напрямую менять игровой state. UI может вызвать host API, но этот API должен быть фасадом: отправить message в другую подсистему, запросить настройку, прочитать состояние или попросить main выполнить контролируемое действие. Например, `visage` не должен сам решать, какие ресурсы demiurg загружает и когда.

Целевой host API для Lua:

- управление игрой: выход, fullscreen/windowed, смена разрешения, сохранение настроек;
- звук: play/stop/state, устройство вывода, громкость;
- чтение игрового состояния: режим приложения, loading progress, статистика мира;
- чтение состояния ресурсов из demiurg;
- debug overlay и метрики движка.

## system и модули

С 2026-12-06 `visage` разделён на общее состояние и модули отрисовки (решение автора: интерфейс
пользователя сам создаёт окна, панелям в игровом мире дополнительные окна ни к чему).

`visage::system` (`system.h`) — общее состояние, само ничего не рисует:

- один `sol::state`; `create_env()` даёт новое окружение с базовыми функциями, у каждого модуля своё;
- шрифт по умолчанию и кэш его размеров (`sized_font`);
- бюджет одного вызова Lua: модуль открывает `system::call_scope(budget, имя)` вокруг вызова,
  превышение инструкций или времени — `utils::error` с владельцем и местом в скрипте.

Модули держат ссылку на `system`, она живёт дольше них. У каждого модуля свой `nk_context` и своя
таблица `nk` (`bindings::nk_binding`), глобального контекста больше нет.

- `visage::user_interface` (`user_interface.h`) — интерфейс пользователя: Lua-entry каждый кадр сам
  создаёт окна. Владеет `nk_context`, буфером draw-команд, entry, ареной SDF-эффектов, выходными
  буферами. Методы прежнего `visage::system` переехали сюда с теми же именами.
- `visage::world_panels` (`world_panels.h`) — панели в игровом мире, см. «Окна в мире».

Порядок работы интерфейса за кадр:Порядок работы за кадр:

1. `input(input_snapshot_t)` - передает ввод в Nuklear.
2. `set_env_number(...)` или host-specific API - обновляет значения, доступные Lua.
3. `update(time, timestamp, rng_state)` - вызывает Lua entry-point.
4. `convert()` - вызывает `nk_convert()` и заполняет POD-буферы вывода.

Lua entry-point задаёт хост (`set_entry_point`); `user_interface` вызывает его каждый кадр с аргументами:

- `time` - длительность кадра;
- `timestamp` - монотонное UI-время;
- `rng_state` - непрозрачное состояние PRNG, предоставленное host'ом.

Ошибки Lua вызываются через `sol::protected_function`: ошибка в UI-скрипте логируется warning'ом, а `visage` пытается закрыть незавершенные Nuklear windows, чтобы не оставить `nk_context` в сломанном состоянии.

## Lua Sandbox

`bindings::create_env()` создает sandbox environment:

- `_G` указывает на сам env;
- разрешены базовые функции вроде `assert`, `pairs`, `pcall`, `tostring`;
- копируются безопасные библиотеки `coroutine`, `string`, `table`, `math`, `utf8`;
- `math.random` и `math.randomseed` удаляются;
- `os` ограничен временем: `clock`, `date`, `difftime`, `time`.

`bindings::basic_functions()` добавляет namespace `base`: упаковку чисел, deterministic PRNG helpers, dice/interval, создание таблиц, очереди обхода, `perf`, `script_stack`, информацию о platform/project.

Lua hook по числу инструкций и времени ставит `system::call_scope` на время одного вызова модуля: превышение — ошибка с source/name/currentline.

## Nuklear Bindings

`libs/bindings` экспортирует таблицу `nk` и набор подтаблиц:

- windows: `begin`, `begin_titled`, `endf`, `window.*`;
- layout: `layout.row_dynamic`, `layout.row_static`, `layout.space_*`, templates;
- groups, trees, widgets;
- basic controls: `text`, `label`, `button`, checkbox/radio/option, sliders, progress, color picker, property, knob;
- edit string, plot, combo, tooltip, popup, contextual/menu APIs;
- enums Nuklear для flags, align, colors, symbols и прочего.

С 2026-12-06 таблица `nk` привязана к своему контексту: `bindings::nk_binding(env, ctx)` ставит `env.nk`, и все её функции работают с этим `nk_context`. Интерфейс пользователя и панели в мире живут рядом, каждый со своей привязкой. Кроме виджетов в таблице есть `nk.canvas` (примитивы в текущее окно: `fill_rect`, `stroke_rect`, `stroke_line`, `fill_circle`, `stroke_circle`, `fill_triangle`, `stroke_arc`, `draw_text`, `text_width`, `font_height`, `draw_image`, `push_scissor`; цвет `0xRRGGBB` или `{r, g, b, a}`) и `nk.input` (мышь контекста: `mouse_position`, `is_mouse_hovering_rect`, `is_mouse_down/pressed/released`, `is_mouse_click_in_rect`, `has_mouse_click_down_in_rect`, кнопки `nk.buttons`). Координаты — пиксели контекста; вызов холста вне окна — критическая ошибка.

Image API (Стадия 1, 2026-07-05): картинка = `visage::image` (POD-хендл `texture_id`+`w`/`h`+`region`, хедер `image.h`, без зависимостей от nuklear/vulkan). `user_interface` регистрирует usertype `image`, таблицу-битмаску `nk.placement` (fill/stretch/scale_ratio/center/left/right/top/bottom + mirror_u/mirror_v) и `nk.image(img [, placement] [, color])` (берёт bounds виджета через `nk_widget`, считает целевой прямоугольник по placement, рисует `nk_draw_image`). Хендл строит хост — `app.image("name")` из загруженной `gpu_texture_resource` (мост к будущему demiurg `require`). Слоты 0–7 (проектный лимит `tex[8]`).

**Кодировка id текстуры (2026-07-06):** одно слово несёт ТИП/MIRROR/ИНДЕКС (`tex_id` в `render_output.h`): `[0..13] индекс | [14/15] mirror u/v | [16..19] тип (=gui_draw_mode) | [20..30] свободно | [31] не используем`. Это убрало эвристики: `convert()` — passthrough упакованного id (нет `is_font_texture`, нет поля `mode`), `font_t::set_texture_id` пакует `type=msdf`, `nk.image` — `type=image`+mirror, фигуры nuklear с `texture.id==0` = `type=solid`. `ui.frag` декодит индекс/тип/mirror сам (маски держать в синхроне). Свободные биты + тип `composite` зарезервированы под Стадию 2.

**Стенсил-эффекты (Стадия 2, 2026-07-06):** `nk.image_gradient{img, mask, fill}` (cooldown — картинка проявляется по градиент-маске, `mask.r<=fill` = проявлено, остальное ×0.35) и `nk.image_mix{comps={≤4 картинки/цвета}, mask}` (4-blend: веса `mask.rgb`+`1-r-g-b`, per-comp картинка-или-цвет, `mask.a`=непрозрачность). Типы `gui_draw_mode` cooldown(4)/mix(5); именованные SDF-поля в `gui_draw_command_t`/`ui_push_t` заменены на generic `uint32 payload[6]` (интерпретация по типу в `ui.frag`); параметры едут тем же `effect_arena`/`userdata`-каналом, что SDF-текст (`ui_image_effect`, `convert()` — диспетчер по типу). Маска и компоненты — индексы в том же bindless (`ui.frag` `tex[8]→tex[16]`). **Bindless v2 (2026-07-06):** asset-текстуры это раздельные `SAMPLED_IMAGE` массив + immutable `SAMPLER`-пул (`sampler_pool=[linear,nearest]`); шейдер собирает `sampler2D(tex[index], samp[sampler_id])`, где `sampler_id` — 4-битное поле в `tex_id`. mix-маска берёт nearest (резкие зоны), cooldown-градиент — linear; контент — по `sampler_id` (дефолт linear). Так выбор семплера per-draw без per-slot immutable (семплеры статичны/малочисленны → пул; слоты динамичны → пара по индексу). GLSL-грабля: собранный `sampler2D` из раздельных допустим ТОЛЬКО в точке использования (в `texture`/`textureSize`) — не вернуть из функции, не в локал, не аргументом; поэтому `S(...)` = `#define`. grad*.png — заглушки (нужен градиент кодом). Тайловый gather сужен до `"textures/grass"`, чтобы маски не попадали в террейн.

НЕ сделано: старые заглушки `nk_image*` в `bindings` (`tree_image_push*`, button-image) не мигрированы на `visage::image`; composite/геральдика (type=3, резерв).

## Шрифты

Шрифт представлен как `visage::font_t`:

- метрики;
- glyph table;
- fallback glyph;
- размер атласа;
- `nk_user_font`;
- texture id GPU-слота.

`font_resource` - многошаговый ресурс:

1. `0 -> 1`: читает файл шрифта в память. Тип `fonts` регистрируется с расширениями
   `visage::font_extensions` (`ttf,otf,woff2,woff`); файл разбирает FreeType, поэтому woff2 требует
   FreeType с brotli, а woff — с zlib. Без них загрузка падает критической ошибкой с id и путём;
2. `1 -> 2`: генерирует MSDF/MTSDF atlas и метрики через `font_atlas_packer`;
3. `2 -> 3`: заливает atlas в GPU через `painter::gpu_texture_resource`.

CPU-шаги нужны main/UI сразу, потому что Nuklear должен знать метрики glyph'ов. GPU-шаг идет через обычный путь demiurg/assets/render и в итоге выставляет `gpu_index`. После этого `font_t::set_texture_id(gpu_index)` обновляет `nk_user_font::texture.id`.

Дополнительные шрифты интерфейс пользователя не хранит: Lua выбирает шрифт demiurg-хендлом и размер через `nk.push_font{font = handle, size = ...}`.

## Текст И SDF-Эффекты

`nk.push_font()` расширен в `user_interface`, потому что bindings не должны зависеть от `font_t`.

Поддержаны варианты:

- `nk.push_font(12)` - только размер;
- `nk.push_font{ font="italic", size=26 }` - именованный шрифт;
- `nk.push_font{ size=34, bold=0.1, softness=..., outline={ color={r,g,b,a}, width=... } }`.

SDF-эффекты складываются в frame arena, а offset записывается в Nuklear userdata. На `convert()` эти параметры запекаются в `gui_draw_command_t`, затем render step передает их в UI shader как push constants.

## Render Output

Рабочий путь вывода UI сейчас находится в `render_output.h`, а не в старом `draw_resource`/`draw_stage` пути. `user_interface::convert()` производит:

- `gui_vertex_t` bytes: `pos`, `uv`, `color`;
- 16-битные индексы;
- `gui_draw_command_t` commands.

`gui_draw_command_t` содержит:

- `elem_count`;
- scissor rect;
- `texture_id`;
- mode: `solid`, `msdf`, `image`;
- параметры SDF-эффекта.

Main отправляет эти буферы render-потоку через broker/write_buffer, а `painter::draw_ui` читает host-visible render-graph ресурсы и выполняет `drawIndexed` по командам.

Mode вычисляется по `texture.id`:

- `0` - solid Nuklear shapes;
- texture id одного из зарегистрированных шрифтов - MSDF text;
- любой другой id - image.

## Окна В Мире

`world_ui.h` строит окна интерфейса, которые стоят не поверх кадра, а в сцене: экраны постов,
таблички, подписи над объектами, полноэкранный пульт. Нижний слой — `world_ui_batch`: C++ открывает
окна в собственном `nk_context`. Над ним модуль `world_panels`: окно панели открывает модуль,
скрипт панели возвращает функцию `draw(...)` (`return draw` или `return {draw = draw}`, аргументы
задаёт хост) и рисует в immediate-режиме Nuklear. Ресурсы панели берут из demiurg: хост до загрузки
скриптов зовёт `use_resources(engine, assets[, scope])`, и у скриптов появляются `request`/`find`/`filter`
из bindings и `require(id)` — модуль `bindings::lua_script_resource` из реестра. Модуль исполняется
один раз в общем окружении, возвращает таблицу и отдаётся обёрткой только для чтения. Только для чтения на всех уровнях скрипт видит и общее окружение
(`nk`, таблицы хоста): свои глобалы он пишет в собственное окружение, а `kit.rows[1].h = …` или
`nk.button = …` — ошибка Lua. Таблицы, которые хост отдаёт своими функциями, он оборачивает сам
(`world_panels::read_only`). Загрузка скрипта (верхний уровень вместе с `require`) идёт под тем же
бюджетом инструкций, что и `draw`. Ввод оператора (`world_ui_pointer`: позиция в пикселях окна и кнопки) получает только
панель в фокусе, одна в кадре и на любом месте в нём (`begin(pointer)`, `draw(..., focused = true, ...)`).
В окружении панелей кроме `nk` из bindings есть `nk.push_font(face, px)`/`nk.pop_font()` (шрифты
пакета), `nk.text_box(rect, text, px, colour, align, padding, face)` (строка, вписанная в ячейку) и
`nk.text_width(text, px, face)`, `nk.font_count()`. Шрифт (`face`) — номер в пакете или хендл шрифта,
который хост назвал `name_face(face, handle)`: скрипт пишет `request("fonts/...")`, а не номер.
Таблица `panel` — тот же холст `world_ui_canvas`, которым рисует C++: прямоугольники в долях окна
(`{x =, y =, w =, h =}`), размеры в пикселях заданы для `world_ui_options::reference_height` и
масштабируются холстом (`panel.fill/stroke/line/disc/text/text_width/image/size/scale/pointer`).
Кнопок мыши у панелей нет (`nk.input` и `nk.buttons` убраны): ввод оператора скрипт читает
действиями — `panel.pressed(action[, r])` (нажато в этом кадре, с `r` — нажатие началось внутри) и
`panel.down(action)`; действие хост связывает с кнопкой указателя (`name_action`). Политика ошибок задаётся модулю
(`panel_settings`): `critical` — `utils::error`, `skip` — предупреждение, кадр панели пропущен,
скрипт выключается после N ошибок подряд.

- `begin()` начинает кадр. `begin_window(name, size_px, placement)` открывает окно и даёт холст;
  между ним и `end_window()` можно рисовать холстом или виджетами `context()`. Кадр можно не
  конвертировать (панели без экрана: стенды, проверки): следующий `begin` сбрасывает его команды.
- Позиция указателя дробная: API ввода Nuklear целочисленный, а пиксель панели в мире — заметная
  доля кнопки, поэтому позиция и место нажатия кладутся в `nk_input` без округления.
- `convert(width, height)` делает один `nk_convert` на все окна. Вершина `world_ui_vertex` — это
  `gui_vertex_t` с номером окна, позиция в локальных пикселях окна. Команды — обычные
  `gui_draw_command_t`, отдельная команда появляется только при смене текстуры.
- Запись окна `world_ui_transform` (64 байта, `utils/shared.h`) задаёт размещение:
  `place_on_surface` — на `utils::world_surface`, `place_on_screen` — в прямоугольник вьюпорта,
  `place_above` — над якорем с перспективным масштабом в пределах и затуханием по дальности.
- `world_ui_clip_position` из `utils/shared.h` считает вершину в шейдере, `project_window` той же
  функцией даёт прямоугольник окна на экране для выбора мышью. Глубина берётся из `clip.w`, поэтому
  окно над якорем требует перспективной проекции.
- Холст `world_ui_canvas` рисует в долях окна: `fill`, `stroke`, `line`, `disc`, `image` и `text`.
  Текст вписывается в ячейку: размер шрифта уменьшается от предпочтительного, пока строка не войдёт.
  Размеры берутся из таблицы `nk_user_font` на каждый целый пиксель от 1 до `max_font_px`.
  `text_width` мерит строку без вписывания, например для подложки под строкой.
- В пакете может быть несколько шрифтов: `world_ui_batch(faces, options)`, где `world_ui_face` —
  `nk_user_font` и его `cap_centre`. У каждого своя таблица размеров и своя текстура атласа; номер
  шрифта — последний аргумент `text`, виджеты Nuklear пишут шрифтом 0. Конструктор с одним
  `nk_user_font` берёт `cap_centre` из `world_ui_options`.
- `cap_centre` — где по высоте ячейки встаёт середина заглавной. `measure_cap_centre(font)` меряет
  его по глифу `H`: Nuklear ставит глиф на `y + offset.y`. У Crimson измерение дало 0,6936 при
  подобранных вручную 0,69 (`submarine_coop`, 2026-12-05).

Фон окна Nuklear прозрачен: его рисует `nk_begin` до того, как окну можно назначить userdata, и без
этого фон попадал бы в команду предыдущего окна. Видимую панель потребитель рисует после
`begin_window`. Ресурсы painter (буферы вершин, индексов, команд и записей окон, материал) и шейдеры
объявляет потребитель; общий шейдер вершин площадок —
`subprojects/playgrounds/common/resources/shaders/world_ui.vert.glsl`. Потребители: PF05
(подписи над объектами) и `submarine_coop` (экраны постов и пульт капитана).

```sh
cmake --build build-release --target visage_world_ui_test -j 8
ctest --test-dir build-release -R 'visage_world_ui_test' --output-on-failure
```

Тест без Vulkan сверяет размещение с прежними шейдерами обоих потребителей и проверяет пакет: номера
окон в вершинах, локальные пиксели, вписывание текста.

## Интеграция В tile_frontier

В `tile_frontier` `visage` работает в main thread:

- main собирает `input_snapshot_t` из input callbacks;
- UI-скрипт находится в `resources/ui/entry.lua`;
- host регистрирует namespace `app` в `script_env()`;
- `app` содержит звук, window/game controls, input action state, app state и loading progress;
- метрики actor simulation передаются как env numbers;
- UI output пишется в render write-buffer channel.

Текущий Lua script уже рисует:

- boot/splash screen;
- loading screen с progress bar;
- game UI;
- actor stats/debug panel;
- sound player demo;
- fullscreen/quit controls;
- демонстрацию шрифтов, outline/bold SDF text и PRNG.

## Что Сейчас Может

На текущем срезе `libs/visage` умеет:

- создать Lua sandbox и Nuklear context;
- загрузить Lua entry-point из файла;
- принимать мышь, колесо, текстовый ввод и базовые клавиши редактирования;
- выполнять UI Lua каждый кадр;
- защищенно обрабатывать Lua errors;
- ловить потенциально зависший Lua через instruction hook;
- экспортировать большую часть immediate-mode API Nuklear в Lua;
- задавать тему Nuklear из Lua-таблицы;
- регистрировать несколько MSDF-шрифтов;
- менять размер и стиль текста из Lua;
- генерировать UI vertices/indices/draw commands без зависимости от Vulkan в public output;
- отдавать UI в `painter::draw_ui`;
- давать host'у доступ к `script_state()` и `script_env()` для регистрации игрового API.

## Техдолг И Направления

- ~~Описать полноценное понятие `image` для Nuklear~~ (Стадия 1 СДЕЛАНА 2026-07-05: `visage::image` + `nk.image`/`nk.placement` + host `app.image`). Осталось: Стадия 2 — стенсил-эффекты (cooldown/4-blend через маск-текстуру, рост контракта draw-команды + `ui.frag`); мигрировать старые `nk_image*`-заглушки bindings на `visage::image`; демиург-ресурс как источник картинки вместо host-моста.
- Убрать раздражающую Lua-функцию `endf` и заменить ее на более нормальное имя `fin`.
- Попробовать расширить Lua API через closable variables/functions Lua 5.4, чтобы UI-код мог безопаснее закрывать окна/groups/popups и не держать ручные begin/end пары.
- Добавить runtime reload Lua UI: пересоздание или очистка state/env, перезагрузка entry files, сохранение/сброс нужного UI state и корректное восстановление Nuklear context.
- Расширять диагностику уже реализованных Lua instruction/wall-time/GC и Nuklear convert budgets (`budget.h`, `system.cpp`); failure streak policy уже существует. Настройку и измерение новых UI consumers проверять отдельно.
- Пересмотреть error policy: код `visage` по возможности не должен ронять движок; явные падения и `assert` стоит свести к минимуму. Для Lua, возможно, заменить обычный `assert` на локальный инструмент, который останавливает выполнение текущего скрипта, возвращает точное место ошибки и не ломает весь runtime.
- Разработать систему числовых units для размеров/координат Nuklear: DPI scaling, привязка к размеру окна, проценты/relative values и корректное восстановление позиции окон при изменении размеров, например `width = 80%`.
- Подумать над UI над юнитами: использовать ли `visage` с несколькими контекстами, отдельный lightweight renderer, или специализированную систему world-space labels/widgets.
- Профилировать и бюджетировать Nuklear: стоимость Lua update, `nk_convert`, аллокации буферов, количество вершин/индексов/команд, рост временных буферов.
- Оформить read-only API к игровому состоянию и demiurg resource system: UI должен читать состояние ресурсов, но не должен напрямую запускать загрузку/выгрузку.
- Довести debug overlay до системного инструмента: FPS, frame timings, actor stats, resource loading, render graph state, sound state, memory/channel budgets.
- Разобраться со старым `draw_resource`/`draw_stage` кодом: удалить или перенести идеи в новый `render_output`/`draw_ui` контракт.
