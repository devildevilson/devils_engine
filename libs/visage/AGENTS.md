# visage — карта правки

Lua/Nuklear UI host и render output. `system.h` — общее состояние (Lua-стейт, окружения, шрифт по
умолчанию, бюджет одного вызова `call_scope`); модули поверх него: `user_interface.h` — интерфейс
пользователя (скрипт сам создаёт окна, input/update/convert), `world_panels.h` — панели в мире (окно
открывает модуль, скрипт — одна функция draw, ввод только у панели в фокусе);
`budget.h` — ограничения; `font_resource.h`, `font_atlas_packer.h`, `font.h` — fonts;
`render_output.h` — draw data; `world_ui.h`/`src/visage/world_ui.cpp` — окна в мире (экраны постов,
подписи над объектами) в собственном native nk_context. Nuklear bindings живут отдельно в libs/bindings.

Общие правила — [корневой AGENTS.md](../../AGENTS.md). Подробное устройство —
[README.md](README.md).

## Границы и контракты

- UI читает snapshots/resources и публикует commands. Не применять gameplay effects из UI/render.
- Lua entry point уже передаётся функцией, scripts/resources разрешаются через engine require.
  Не возвращать отдельный file loader в visage.
- Instruction/wall-time/GC/convert budgets и failure streak policy уже существуют. Доработка
  диагностики возможна, но задача «ввести бюджеты с нуля» устарела.
- Font/image durable references — resource_handle. Atlas/draw buffers нельзя освобождать, пока
  GPU читает поколение output; сохранять font metrics и descriptor lifetime.
- `system` живёт дольше своих модулей; у каждого модуля свой nk_context и своя `bindings::nk_binding`
  в своём env. Новый способ отрисовки — новый модуль, а не переключение контекста.

- World UI: один `nk_convert` на все окна кадра, номер окна запекается в вершину из command userdata.
  Фон окна Nuklear прозрачен (он выпускается в `nk_begin` до назначения userdata), видимую панель
  рисует потребитель. Вершина общая двум окнам или nk_convert отказал — `utils::error`.
  Запись окна и формула размещения — `utils/shared.h`; шейдер вершин — у потребителя
  (площадки: `subprojects/playgrounds/common/resources/shaders/world_ui.vert.glsl`).
- World UI input: указатель (`world_ui_pointer`) пишется в `nk_input` после `nk_input_*` дробным;
  не возвращать округление до пикселя. Кадр без `convert` сбрасывается в `begin` (`nk_clear`),
  иначе память команд растёт; проверка — случай указателя в `visage_world_ui_test`.
- World panels: скрипт возвращает draw (функцию или таблицу с `draw`), глобальное имя `draw` не ищется.
  Ресурсы — `use_resources` (до load): `request`/`find`/`filter` из bindings и `require(id)` модуля
  `lua_script_resource`; шрифт скрипт выбирает хендлом (`name_face`), ввод — действиями (`name_action`,
  `panel.pressed/down`), кнопок мыши (`nk.input`, `nk.buttons`) у панелей нет. Холст `panel` в долях окна
  масштабирует пиксельные размеры от `reference_height`; указатель в долях считается в double от
  позиции мыши Nuklear (float там сдвигал состояние replay). Модули и общее окружение (`nk`, таблицы хоста) скрипт видит
  через `read_only` на всех уровнях (userdata-обёртка, не таблица-прокси: иначе rawset), таблицы, которые хост
  отдаёт своими функциями, он оборачивает сам. Верхний уровень скрипта — под бюджетом draw. Проверки
  отказов — `submarine_coop_screens_verify` (verify_failures).
- World UI fonts: таблица размеров на каждый шрифт пакета (`world_ui_face`), номер шрифта 0 у
  виджетов Nuklear. Атласы шрифтов в descriptor биндит потребитель. Неизвестный номер шрифта,
  шрифт без width/query или `cap_centre` вне [0, 1] — `utils::error`.

## Проверка

Public headers: `devils_public_headers`; `public_link_visage` линкует только
`devils_engine::visage` и проверяет его usage requirements без aggregate target.

Бюджеты/host проверяются через `simul_lifecycle_test` и профильные consumer smokes;
font/asset preparation — `painter_shader_prepare_test`. World UI без Vulkan — `visage_world_ui_test`;
другого функционального UI test executable сейчас нет.
Изменение nk output/шрифтов требует визуального прогона UI; наличие headless tests его не заменяет.

Собирать из корня: `cmake --build build-release --target <test_target> -j 8`, затем
`ctest --test-dir build-release -R '<test_target>' --output-on-failure`.
Выбирать проверки по изменению; полный прогон всей библиотеки ради правки текста не нужен.
