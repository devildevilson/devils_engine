# Playgrounds

Здесь живут небольшие независимые площадки движка. Каждая лаборатория имеет код для сортировки,
человеческое имя и собственный `README.md` с командами запуска и границами эксперимента.

## Правила структуры

- `common/` содержит только уже доказанную общую оболочку: camera/runtime controls, debug views,
  capture и маленькие fixtures. Feature-код конкретной лаборатории туда заранее не переносится.
- Лаборатория владеет своим executable, resources и экспериментальным кодом. Она не линкуется с
  target другой лаборатории.
- Более поздняя лаборатория может начать с выборочной копии или зафиксированного baseline ранней,
  но дальнейшие правки остаются независимыми. Например, `PF06` использует доказанные возможности
  `PF01`–`PF05`, однако расширение ранней gallery не обязано менять `PF06`.
- Общий painter-контракт после доказательства переносится в `libs/painter`, а не образует скрытую
  цепочку наследования между лабораториями.
- README каждой площадки отвечает на вопросы: что проверяется, что запускать, куда смотреть, где
  менять параметры, что входит в первый срез и по каким признакам он закрыт.

## Каталог

| Код | Директория | Состояние | Назначение |
| --- | --- | --- | --- |
| `AU01` | `AU01_spatial_audio` | завершена, OpenAL path архивирован | исторический miniaudio/OpenAL spatial A/B |
| `AU02` | `AU02_directional_coloration` | работает | production miniaudio coloration A/B |
| `PF01` | `PF01_forward_plus` | закрыта | 3D laboratory shell и Forward+ |
| `PF02` | `PF02_shadows` | закрыта | shadow maps и их диагностика |
| `PF03` | `PF03_post_processing` | закрыта | расширяемая независимая post-effect gallery |
| `PF04` | `PF04_stencil_effects` | закрыта | stencil, independent masks, spatial window и static/dynamic front/back effects |
| `PF05` | `PF05_scene_effects` | закрыта | SDF, decals, particles/weather, cel shading, billboards и world-space UI |
| `PF06` | `PF06_submarine_light_room` | закрыта | тёмная сцена для `submarine_coop` |
| `PF07` | `PF07_party_environment` | закрыта | небесная механика, атмосфера, экспозиция, две тени и proxy-долина |
| `PF08` | `PF08_weather_effects` | закрыта | погода, осадки, surface memory, lightning и aurora в динамически освещённом мире |
| `PF09` | `PF09_territory_zoning` | активна | стриминг плоских игровых зон, проходы-рёбра и движение |
| `PF10` | `PF10_functional_planet` | активна, high-res lightweight display + adjacency работают | displaced sphere, 4032-node land graph, mountain barriers, smooth borders/hydrology, surface text и selection |
| `PF11` | [`PF11_glb_asset`](PF11_glb_asset/README.md) | закрыта | GLB/glTF через `demiurg`, Ozz, CPU/GPU skinning и morph-анимация |
| `PF12` | [`PF12_ktx2_textures`](PF12_ktx2_textures/README.md) | эксперимент | упаковка RGBA8 и UASTC в KTX2, Zstd и загрузка через `demiurg` |
| `GN01` | `GN01_generator_contract` | закрытый contract fixture, обслуживается | pipeline, buffers, determinism; общий CLI/resources |
| `GN02` | `GN02_planet_generator` | planet fixture, обслуживается | planet package, graph tools и viewer |
| `GN03` | `GN03_streaming_volume` | streaming fixture, обслуживается | volume surface, arena, world memory; shell также используется GN09 |
| `GN04` | `GN04_texture_generation` | device fixture | GPU queue; без GPU проверка может пропустить сверку |
| `GN05` | `GN05_constraint_collapse` | constraint fixture, обслуживается | declared/learned/graph; общий CLI/resources |
| `GN06` | `GN06_dungeon_layout` | граница среза описана в локальном AUDIT | structure, motifs, site layout |
| `GN07` | `GN07_location_brief` | самостоятельный brief/graph/plan fixture | без зависимости от originator |
| `GN09` | `GN09_local_adventure` | закрыта | потоковый подводный мир: биомы, сеть главных узлов, рельеф с опорами, аванпосты в породе, экспедиционные пещеры; лодка 34×12 м, все правила в originator TAVL/Lua/DS, окно GN03 |
| `LC01` | [`LC01_localized_messages`](LC01_localized_messages/README.md) | эксперимент | TAVL-каталог, Lua, семантические фрагменты и раскладка Nuklear |
| `NET06` | `NET06_in_memory_transport` | закрыта | детерминированные delay/loss/reorder/duplicate/bandwidth/reconnect без сокетов |
| `NET07` | `NET07_replication_baselines` | закрыта | explicit baseline/delta replication поверх fault laboratory |
| `PHY01` | `PHY01_jolt_basics` | активна | Jolt runtime/world ownership, rigid bodies, queries, jobs и deterministic math probe |
| `PHY02` | `PHY02_bounded_physics` | закрыта | ограниченные пары и запросы, учёт памяти и сравнение штатного пула Jolt с `atomic_pool` |
| `PHY03` | [`PHY03_ragdoll`](PHY03_ragdoll/README.md) | закрыта | капсула, рэгдолл, торможение платформы, подъём и два режима FPS-камеры |
| `PHY04` | [`PHY04_reference_frames`](PHY04_reference_frames/README.md) | закрыта | смена начала, движущийся отсек и объединение серверных физических зон |
| `PHY05` | [`PHY05_submarine_compartments`](PHY05_submarine_compartments/README.md) | закрыта | пара GLB + TAVL: корпус, отсеки, сетка обшивки 0,125 м, затопление по закону отверстия, струи, сбивание и кукла, настил-решётка, рубка, наружный кожух, ремонт и шлюзы |

`anomalous_weather` оставлена в parking lot без номера: она вернётся после PF10, но следующий свободный
номер заранее за ней не закрепляется.
