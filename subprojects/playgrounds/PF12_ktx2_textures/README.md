# PF12 — KTX2, UASTC и Zstd

Консольная площадка упаковывает одно RGBA8-изображение в четыре KTX2-файла. Текстуры лежат
в `textures/` модуля и загружаются через `demiurg` и `synchronous_loader`. Для одного ресурса
можно отдельно вывести формат, размеры контейнера и данные уровня. Площадка работает на CPU.

| ID | Данные уровня | Суперсжатие |
|---|---|---|
| `textures/rgba8` | RGBA8 | — |
| `textures/rgba8_zstd` | RGBA8 | Zstd, уровень 9 |
| `textures/uastc` | UASTC, блоки 4×4 | — |
| `textures/uastc_zstd` | UASTC, блоки 4×4 | Zstd, уровень 9 |

При загрузке libktx распаковывает Zstd. Для UASTC площадка затем транскодирует блоки в RGBA8,
чтобы сравнить пиксели с исходником. Обе версии RGBA8 должны дать исходные байты, а Zstd-версия
UASTC должна дать те же блоки и тот же декод, что UASTC без суперсжатия. RMSE показывает ошибку
UASTC относительно исходника по четырём 8-битным каналам. [Спецификация KTX2](https://registry.khronos.org/KTX/specs/2.0/ktxspec.v2.html) · [API записи libktx](https://github.khronos.org/KTX-Software/libktx/group__writer.html)

## Запуск

```sh
cmake --build build-release --target PF12_ktx2_textures -j 8
pf12=build-release/subprojects/playgrounds/PF12_ktx2_textures/bin/PF12_ktx2_textures
"$pf12" --pack=/tmp/pf12-demo
"$pf12" --module=/tmp/pf12-demo --texture=/textures/uastc_zstd
"$pf12" --pack=/tmp/pf12-photo --png=/path/to/image.png
ctest --test-dir build-release -R '^PF12_ktx2_roundtrip$' --output-on-failure
```

После добавления площадки в существующее дерево сборки может потребоваться `cmake -S . -B build-release`,
чтобы зарегистрировать новую цель. Без `--png` упаковщик берёт встроенный рисунок 128×96 с альфа-каналом.
`--pack` записывает или заменяет четыре одноимённых KTX2 в указанном модуле и сразу проверяет их через
реестр. `--module` принимает каталог или архив ZIP с тем же расположением `textures/`. Поддерживаются
2D-текстуры с одним уровнем до 2048×2048, RGBA8 или UASTC. При записи PNG импортируется как RGBA8 sRGB.
Автотест повторяет упаковку, отдельно загружает готовый KTX2 и проверяет отказ на усечённом файле.

## Первый прогон

2026-12-02, Release, libktx 4.4.2, встроенный рисунок 128×96. Во всех четырёх случаях декод даёт
49 152 байта RGBA8.

| Вариант | Файл, байт | Уровень на диске, байт | Уровень после Zstd, байт |
|---|---:|---:|---:|
| RGBA8 | 49 396 | 49 152 | 49 152 |
| RGBA8 + Zstd | 34 710 | 34 466 | 49 152 |
| UASTC | 12 496 | 12 288 | 12 288 |
| UASTC + Zstd | 3 721 | 3 525 | 12 288 |

RMSE UASTC составил 0,697 из 255 на канал. Размеры и ошибка относятся к этому рисунку.
