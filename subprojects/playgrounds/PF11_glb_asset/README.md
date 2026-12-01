# PF11 — GLB, skinning и morph-анимация

Площадка загружает GLB и glTF через `demiurg` и `synchronous_loader`.
Конфигурация графа и шейдеры приходят из реестра площадки. `devils_engine::cgltf` (`v1.15`) читает индексную
геометрию, непрозрачные материалы, скелеты и клипы. PF11 собирает `LINEAR`-треки TRS
через Ozz AnimationBuilder и семплирует их на CPU через SamplingJob. Семплер glTF обрабатывает
`STEP` и morph-веса. PF11 вычисляет иерархию на CPU. В режиме `--skinning=gpu` один
`per_frame` storage-буфер содержит палитру матриц, матрицы нормалей и morph-веса.
Вершинный шейдер применяет morph-дельты и skinning. Исходные вершины, веса суставов,
morph-дельты, индексы и UV записываются при загрузке модели. Режим `--skinning=cpu`
считает деформацию на CPU и пишет готовые вершины в кадровый буфер.

Поддерживаются `LINEAR` и `STEP`, до четырёх суставов на вершину и morph-дельты позиций
и нормалей. Для непрозрачных материалов площадка читает PNG из `bufferView` и внешних файлов, базовый цвет,
metallic-roughness, нормали и эмиссию. Шейдер использует упрощённое освещение.
Текстуры загружаются с линейной фильтрацией и repeat по UV, сторона ограничена 1024 пикселями
для предпросмотра. Дополнительные эффекты материалов вроде `KHR_materials_specular` пропускаются.
Снимки сохраняются через `painter::frame_readback`. При необратимом или неконечном преобразовании
для нормалей `--inspect`, CPU-deform и GPU-палитра завершаются с диагностикой модели, клипа, узла
и времени.

## Модели

- **Cyber Girl**, Rotmill. Файл по умолчанию — `exclude/cyber_girl.glb`. Клип `Idle2`
  и два скелета. [Sketchfab](https://sketchfab.com/3d-models/cyber-girl-46640796f0dd4fbab5eba5262d542e25) · [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)
- **Needle OC**, CataRackta. Файл — `exclude/needle_oc.glb`. Один клип, один скелет
  и три канала morph-весов. [Sketchfab](https://sketchfab.com/3d-models/needle-oc-2d523b639c79407daff09ed23491e706) · [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)

Оба GLB подключаются как локальные файлы. Снимки показывают модели с камерой и освещением площадки.

## Запуск

```sh
cmake --build build-release --target PF11_glb_asset -j 6
build-release/subprojects/playgrounds/PF11_glb_asset/bin/PF11_glb_asset
build-release/subprojects/playgrounds/PF11_glb_asset/bin/PF11_glb_asset --model=exclude/needle_oc.glb
build-release/subprojects/playgrounds/PF11_glb_asset/bin/PF11_glb_asset --model=exclude/needle_oc.glb --inspect
build-release/subprojects/playgrounds/PF11_glb_asset/bin/PF11_glb_asset --clip=1 --time=2 --frames=3 --validation --dump=/tmp/pf11.png
```

`--model=PATH` выбирает GLB, `--clip=0` показывает исходную позу. WASD вращает камеру,
Q/E меняет расстояние, пробел ставит клип на паузу, Escape закрывает окно.

## Проверка без окна

```sh
cmake --build build-release --target PF11_glb_asset -j 8
ctest --test-dir build-release -R '^PF11_fixture_' --output-on-failure
```

В `tests/fixture` две сцены TAVL, треугольник с одним суставом и внешний буфер на 244 байта.
Первая проверка разрешает имя клипа, экспорт примитива и зависимость через `demiurg`, затем
сверяет движение трёх вершин на 1 м с допуском 1 мм. Вторая проверяет код отказа `1` на ключе `STEP` в 0,25 с
и контекст диагностики. Обе проверки запускают `--inspect` без GPU и моделей из `exclude/`.

## Сравнение CPU и GPU skinning

```sh
PF11=build-release/subprojects/playgrounds/PF11_glb_asset/bin/PF11_glb_asset
$PF11 --model=exclude/needle_oc.glb --clip=1 --skinning=cpu --frames=210 --profile
$PF11 --model=exclude/needle_oc.glb --clip=1 --skinning=gpu --frames=210 --profile
```

Профиль выводит p50 и p95 для семплирования позы, CPU-деформации или подготовки палитры,
записи анимационных данных в mapped-буфер и GPU-пасса `model_scene`. `model_scene` включает
отрисовку модели целиком. Объём записи считается отдельно от времени GPU. Первые 30 кадров
уходят на прогрев (`--frames=210`). Время клипа в замере продвигается на 1/60 с на кадр.
Для проверки изображения оба режима можно запустить с `--time=2 --frames=4 --dump=/tmp/pf11.png`.

Замер 2026-11-30. Release, Intel Iris Xe (RPL-U), 1100×850, клип №1, 210 кадров на режим.
По 180 отсчётов для CPU и 177 для GPU. Validation была включена отдельно при проверке кадров.

| Модель и режим | Данные анимации, байт/кадр | Поза CPU, p50/p95 мс | Деформация или палитра CPU, p50/p95 мс | Запись, p50/p95 мс | `model_scene` GPU, p50/p95 мс |
|---|---:|---:|---:|---:|---:|
| Needle OC, CPU | 1 167 296 | 0,0250 / 0,0328 | 0,5809 / 0,6279 | 0,0793 / 0,0923 | 2,0373 / 2,1315 |
| Needle OC, GPU | 16 736 | 0,0333 / 0,0488 | 0,0030 / 0,0042 | 0,0012 / 0,0021 | 2,3132 / 2,4446 |
| Cyber Girl, CPU | 951 808 | 0,0212 / 0,0282 | 0,3370 / 0,4021 | 0,0604 / 0,0738 | 1,7831 / 1,8259 |
| Cyber Girl, GPU | 21 392 | 0,0184 / 0,0237 | 0,0025 / 0,0033 | 0,0010 / 0,0015 | 1,8915 / 1,9371 |

Одноразовые данные для GPU-деформации заняли 6,08 МиБ у Needle OC и 2,27 МиБ у Cyber Girl.
Сравнение RGB8 в 1100×850 при фиксированном времени. У Needle OC на 2-й и 6-й секундах
разошлись 14 и 19 пикселей из 935 000, максимум 1 из 255 на канал. У Cyber Girl на 2-й
секунде разошлись 39 пикселей, из них у одного разница превысила 2 из 255.
Debug с Vulkan validation дал те же расхождения на 2-й секунде у обеих моделей.

## Сцена из модуля

`--module` открывает реестр demiurg, `--scene` выбирает TAVL по ID. `--overlay` добавляет
модуль с более высоким приоритетом. Для внешних данных относительный URI glTF сначала
разрешается от файла модели. PF11 ищет полный ключ, затем пробует снять последнее расширение
файла и повторяет поиск. Формат проверяется по найденному ресурсу. В этом срезе модель лежит
под `models/`, буферы под `buffers/`, PNG под
`textures/`. Например, `models/cyber.gltf` может ссылаться на `../buffers/cyber.bin` и
`../textures/metal.png`. GLB можно положить туда же и оставить данные встроенными.

`scenes/demo.tavl` может выбрать клип из модели и опубликовать нужные части под её ID.

```tavl
model = "/models/needle_oc"
clip = "/models/needle_oc:animations/Idle"
exports = [
  { source = "animations/Animation", name = Idle },
  { source = "meshes/Body_Body_0", name = Body },
  { source = "materials/Body" },
  { source = "textures/9", name = Body_baseColor },
  { source = "skins/0" },
]
```

`source` использует селектор `массив/имя` или `массив/индекс`. Индексы glTF начинаются с нуля.
Например, `meshes/Body_Body_0/primitives/0` выбирает первый примитив. Числовой селектор всегда
означает индекс, а неоднозначное имя требует выбора по индексу. Поле `name` задаёт имя под тем же
массивом, например `models/needle_oc:meshes/Body`. Индекс `textures/9` взят из карты базового цвета
материала `Body` в этой версии Needle OC.

Полный индекс принадлежит модели. Площадка публикует в общем реестре только `exports` и выбранный
клип. Опубликованная часть ссылается на индекс документа и загружается вместе с моделью.
`--inspect` выводит опубликованные ID и индексы.

Стабильные привязки клипов через отдельный TAVL также поддерживаются.

```tavl
model = "/models/cyber"
clip = "/clips/locomotion:idle"
```

`clips/locomotion.tavl` может публиковать несколько именованных привязок через `//---`.
Поле `source` совпадает с именем клипа в glTF выбранной модели. Пустое `clip = ""` в сцене
выбирает исходную позу.

```tavl
name = idle
source = Idle2
//---
name = another_idle
source = Idle2
```

```sh
build-release/subprojects/playgrounds/PF11_glb_asset/bin/PF11_glb_asset \
  --module=exclude/pf11_module --scene=scenes/demo --inspect
```
