# PF11 — GLB, skinning и morph-анимация

Площадка загружает самодостаточный GLB через `demiurg::folder_module` и `synchronous_loader`.
Конфигурация графа и шейдеры приходят из реестра площадки. `devils_engine::cgltf` (`v1.15`) читает индексную
геометрию, непрозрачные материалы, скелеты и клипы. CPU семплирует TRS и morph-веса,
применяет morph-дельты перед skinning и передаёт деформированные вершины в буфер текущего кадра.
Индексы и UV загружаются в `painter::assets_base` один раз.

Поддерживаются `LINEAR` и `STEP`, до четырёх суставов на вершину и morph-дельты позиций
и нормалей. Для непрозрачных материалов площадка читает встроенные PNG, базовый цвет,
metallic-roughness, нормали и эмиссию. Шейдер использует упрощённое освещение.
Текстуры загружаются с линейной фильтрацией и repeat по UV, сторона ограничена 1024 пикселями
для предпросмотра. Дополнительные эффекты материалов вроде `KHR_materials_specular` пропускаются.
Снимки сохраняются через `painter::frame_readback`.

## Модели

- **Cyber Girl**, Rotmill. Файл по умолчанию — `exclude/cyber_girl.glb`. Клип `Idle2`
  и два скелета. [Sketchfab](https://sketchfab.com/3d-models/cyber-girl-46640796f0dd4fbab5eba5262d542e25) · [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)
- **Needle OC**, CataRackta. Файл — `exclude/needle_oc.glb`. Один клип, один скелет
  и три канала morph-весов. [Sketchfab](https://sketchfab.com/3d-models/needle-oc-2d523b639c79407daff09ed23491e706) · [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)

Оба GLB подключаются как локальные файлы. Снимки показывают модели с камерой и освещением площадки.

## Запуск

```sh
cmake --build build-debug --target PF11_glb_asset -j 6
build-debug/subprojects/playgrounds/PF11_glb_asset/bin/PF11_glb_asset
build-debug/subprojects/playgrounds/PF11_glb_asset/bin/PF11_glb_asset --model=exclude/needle_oc.glb
build-debug/subprojects/playgrounds/PF11_glb_asset/bin/PF11_glb_asset --model=exclude/needle_oc.glb --inspect
build-debug/subprojects/playgrounds/PF11_glb_asset/bin/PF11_glb_asset --clip=1 --time=2 --frames=3 --validation --dump=/tmp/pf11.png
```

`--model=PATH` выбирает GLB, `--clip=0` показывает исходную позу. WASD вращает камеру,
Q/E меняет расстояние, пробел ставит клип на паузу, Escape закрывает окно.
