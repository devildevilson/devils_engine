# libs/utils

`libs/utils` - общий набор низкоуровневых инструментов, которые используются остальными
подпроектами движка. Сюда попадают структуры данных, аллокаторы, потоковые примитивы,
хеширование, сериализация, работа с файлами, временем, строками и разные небольшие
инфраструктурные функции.

Идея библиотеки прагматичная: если в конкретной системе появляется удачная обобщаемая
механика, которую можно переиспользовать в других местах, ее стоит переносить сюда.
Байтовый codec из `aesthetics` и секционная схема из `network` теперь находятся здесь;
доменные библиотеки отвечают только за свою проекцию состояния.

## Примеры API в тестах

- [Передать контекст загрузки через `safe_handle_t`](../../subprojects/tests/utils_general_test.cpp#L40).
- [Получить seed по имени этапа](../../subprojects/tests/utils_general_test.cpp#L61)
  и [зарегистрировать плотный ID в `string_pool`](../../subprojects/tests/utils_contract_test.cpp#L176).
- [Получить объект по смещению в арене](../../subprojects/tests/utils_general_test.cpp#L85)
  и [создать и уничтожить объекты в пуле](../../subprojects/tests/utils_contract_test.cpp#L227).
- [Найти ближайшую точку с фильтром](../../subprojects/tests/utils_general_test.cpp#L107)
  и [обновить позицию в сетке](../../subprojects/tests/utils_general_test.cpp#L126).
- [Восстановить структуру через кандидата](../../subprojects/tests/utils_serialization_test.cpp#L23),
  [распаковать zstd в буфер известного размера](../../subprojects/tests/utils_general_test.cpp#L146),
  [разрешить путь и атомарно обновить файл](../../subprojects/tests/utils_contract_test.cpp#L462)
  и [преобразовать UTF-16 и UTF-8](../../subprojects/tests/utils_general_test.cpp#L164).
- [Разбить работу на диапазоны](../../subprojects/tests/thread_general_test.cpp#L231),
  [передать сообщение с байтами](../../subprojects/tests/thread_general_test.cpp#L388),
  [прочитать последний снапшот](../../subprojects/tests/thread_general_test.cpp#L431)
  и [поставить игровые часы на паузу](../../subprojects/tests/timeline_test.cpp#L12).

Примеры с меткой `[example]` можно запустить отдельно после сборки соответствующих целей.

```sh
cmake --build build-release --target utils_general_test utils_contract_test utils_serialization_test thread_general_test timeline_test -j 8
ctest --test-dir build-release -R '\[example\]' --output-on-failure
```

## Что сейчас умеет подпроект

### Базовый слой

`utils/core.h` сейчас является перегруженным фундаментальным заголовком. В нем лежат:

- ошибки, предупреждения, логирование и assert-обертки с `std::source_location`;
- небольшие математические helpers: округление, `align_to`, `next_power_of_2`, min/max и
  похожие функции;
- функции печати и трассировки;
- пути приложения/кеша/проекта;
- получение имени CPU;
- CRC32C helpers;
- перегрузки для преобразования строк разных Unicode-представлений.

Это удобно как единая точка входа, но заголовок уже смешивает диагностику, математику,
платформенные пути, Unicode и хеширование. Его стоит оставить как совместимый umbrella-header,
но внутренне разнести на более узкие файлы.

### Файлы, строки, время и локаль

- `fileio.h` дает чтение, запись и append целого файла, а также проверки `exists`, `size`,
  `is_directory`, `is_regular_file`. Проверки не бросают исключений. Чтение возвращает
  `std::expected`: `read<Byte>(path)` — байты в двоичном режиме (`std::byte` по умолчанию,
  `uint8_t`, `char`); `read_text(path)` — строка в текстовом режиме. Ошибка
  `read_error` различает `not_found`, `not_regular` и `read_failed`, `describe` даёт текст.
  Пустой файл — годный пустой результат. Что из ошибок критично, решает вызывающий: кэш
  считает их промахом, файл, найденный листингом модуля, — `utils::error`.
- `atomic_file.h` дает same-directory RAII-транзакцию для durable replacement. Writer
  эксклюзивно создаёт `target.tmp`, пишет данные, flush-ит файл, атомарно заменяет target и
  синхронизирует parent directory. До commit старая версия остаётся authoritative;
  abort/destructor удаляет temp. `recover_atomic_file` удаляет stale temp после crash и
  вызывается только когда writer для target гарантированно не работает. Ошибка содержит
  точную stage, `std::error_code` и признак, успел ли rename стать committed.
- `string-utils.hpp` содержит split/trim/slice, case-insensitive поиск, парсинг чисел и
  dice-строк.
- `time-utils.hpp` содержит timestamp helpers, форматирование UTC/local времени, счетчики
  длительности, `app_clock`, `app_timer`, `game_date` и экспериментальную календарную
  систему.
- `locale-utils.hpp` хранит компактный код локали в 32-битном контейнере.
- `patterns.h` содержит проверки строковых паттернов: число, IP, валидное имя, ключ
  локализации, split по паттерну.
- `utf/utf.hpp` содержит валидацию и конвертацию UTF-8/UTF-16/UTF-32.

### Хеши, id и случайные числа

- `hash.h` содержит constexpr-миксеры и Murmur3 x86 32-bit для строковых id.
- `deterministic_math.h` — функции с одинаковыми битами на всех платформах, в отличие от libm
  (glibc 2.39 / 2.41–2.43 / 2.44 дают три разных набора, MSVC CRT — четвёртый):
  - float `sin/cos/sin_cos` адаптированы из Jolt Physics 5.6.0 (MIT attribution сохранена) и
    побитово сверяются с Jolt corpus. Cody-Waite reduction принимает только конечные углы с
    `abs(angle) <= 100000`; вне диапазона — canonical NaN, caller сначала нормализует угол;
  - double `sin cos tan asin acos atan atan2 exp exp2 expm1 log log2 log10 log1p pow hypot cbrt
    sinh cosh tanh asinh acosh atanh` в `src/utils/deterministic_math.cpp` —
    дословный порт musl 1.2.5 (fdlibm/FreeBSD msun и ARM optimized-routines; MIT и уведомление Sun),
    побитово равен libm musl. Полный диапазон аргументов, < 1 ULP; любой NaN на выходе — один
    canonical NaN. Float-аргумент выбирает перегрузки Jolt, double — порт.
  `devils_engine::options` отключает FP contraction у всех C++ consumers — без этого контракта нет.
  Не перенесены: float-варианты вне sin/cos (берите double), erf/gamma, fmod/sqrt не нужны — точны.
- `deterministic_sort.h` содержит фиксированную quicksort/insertion-sort реализацию из Jolt вместо
  platform-dependent `std::sort`. Она намеренно не stable: canonical caller обязан добавить
  tie-breaker, если эквивалентные элементы различимы. Каноническая сериализация map уже использует её.
- `string_id.h` разделяет два сценария: stateless `string_hash` через rapidhash и
  `string_pool`, который выдает плотные последовательные id для заранее зарегистрированных
  строк.
- `type_traits.h` содержит type-id, function traits, проверки контейнеров/мап и другие
  compile-time helpers.
- `prng.h` содержит набор PRNG семейств: splitmix, xorshift/xoroshiro/xoshiro, PCG, CMWC и
  функции смешивания seed.
- `dice.h` строит поверх PRNG броски кубиков и выбор интервала.
- `sha256.h`/`sha256cpp.h` дают C и C++ обертки SHA-256.
- `hmac.h` — HMAC-SHA256 поверх них: конкретный примитив для внедряемых MAC-политик
  (`network/credential.h` примитив не выбирает; потребители — frontier_online и NETLAB01).

### Сериализация и сжатие

- `serialization.h`, namespace `utils::serial`: little-endian `writer`/`reader`,
  `serialize`/`deserialize` агрегатов, контейнеров и `adapter<T>`, layout fingerprint.
  Writer дописывает в конец `vector<byte>`; для новой записи владелец делает `clear()`.
  `writer(buffer, false)` запрещает рост capacity; `good()==false` означает частичный
  scratch, который нельзя публиковать. Входные spans не должны ссылаться на выходной буфер.
  Reader ограничивает байты, число декодируемых значений и глубину (`decode_limits`),
  принимает только 0/1 для bool/presence. Он изменяет кандидат, а не обеспечивает rollback.
- `serial_glm.h`: канонические `adapter<glm::vec2/3/4>` (`"glm.vec2f"`...), `glm::dvec3`
  (`"glm.vec3d"`, f64) и `glm::quat` (`"glm.quatf"`, x y z w); имена входят в layout-хеш и
  отпечатки схем, менять их — менять байты у всех потребителей.
- `state_schema.h`: полный документ из явно версионированных секций с устойчивыми id.
  `write(host, document, section_scratch)` переиспользует обе capacity и допускает рост;
  `try_write` — ограниченный вариант. Декодирование и проверки идут в `Host::staging_type`,
  затем единственный `noexcept` callback публикует готовое состояние. Потенциально падающую
  подготовку runtime нужно делать до публикации. Сортировка map и пользовательские adapters
  могут выделять память: повторное использование байтовых буферов не означает zero-allocation.
  `emit_canonical` и варианты `write` с выходным writer/буферами возвращают `bool`;
  отказ секции распространяется до вызывающего. Вариант `write(host)`, возвращающий vector,
  выдаёт пустой vector при отказе (валидный секционный документ всегда непустой).
  После `writer::fail()` обычные записи и backpatch ничего не меняют.
- `serialization_sink.h`: `seal`/`unseal` для произвольного канонического payload,
  checksum, zstd и необязательное preview. `seal` имеет вариант с двумя переиспользуемыми
  буферами. `unseal` публикует payload и preview только после полной проверки; лимит
  распакованного payload по умолчанию 256 MiB, задаётся последним аргументом.
  Checksum обнаруживает повреждение, но не аутентифицирует отправителя.
- C++/Lua и TAVL/Lua data conversion принадлежит `bindings_base/data_conversion.h`;
  удалённый `named_serializer.h` больше не генерирует Lua text и не предоставляет JSON API.
- `compression.h` дает zstd-сжатие общего назначения с уровнями `fast`, `normal`, `high`,
  `best` и vector-обертками.

ECS payload остаётся в `aesthetics::serial::dump_world/stage_world`; композиция полного
checkpoint принадлежит проекту, пример — `tile_frontier/core/actor_checkpoint.h`.
Zpp и glaze удалены из исходников и зависимостей сборки. Demiurg profiles используют TAVL.

### Аллокаторы и управление памятью

- `stack_allocator` - линейная арена фиксированного размера с `clear`, offset helpers и
  `create` для trivially destructible типов.
- `stack_allocator_mt` - атомарная версия линейной арены.
- `fixed_pool_mt` — пул целых блоков со свободным списком под мьютексом. Используется для
  маленьких задач в `thread::atomic_pool`.
- `dynamic_stack_allocator` - растущая линейная арена с grow policy.
- `dynamic_allocator` - растущий контейнер для объектов разного размера с итерацией по
  размещенным блокам.
- `arena_allocator` - арена с заголовками аллокаций и частичным `free`.
- `block_allocator`/`block_allocator_mt` - блочные аллокаторы с free-list и возможностью
  выделять новые memory chunks.
- `memory_pool<T>` - typed pool с блочной дозагрузкой памяти и возвратом объектов в free-list.
- `cleanup` - RAII-вызов callback при выходе из scope.
- `safe_handle_t` - type-tagged `void*` handle с проверкой типа через `utils::type_id`.

Эти инструменты покрывают разные жизненные циклы памяти: frame/stack аллокации, пул задач,
пулы однотипных объектов и ручные арены. Сейчас их стоит документировать не как
взаимозаменяемые аллокаторы, а как разные политики владения и освобождения.

### Потоки и межпоточные каналы

В `devils_engine/thread` лежат два поколения инструментов.

Актуальный слой для межпоточного обмена:

- `spsc_queue<T>` - фиксированная SPSC FIFO-очередь. При переполнении возвращает `false` и
  дропает новое сообщение.
- `mailbox<T>` - latest-wins triple-buffer для снапшотов. Продюсер пишет в `write_slot()` и
  публикует, consumer забирает самый свежий слот через `consume()`.
- `byte_ring` - SPSC byte arena с монотонными позициями и contiguous allocation.
- `payload_channel<Msg>` - `spsc_queue<Msg>` плюс `byte_ring` для сообщений с byte payload.
  Сообщение должно хранить `pos` и `size`.

Эти примитивы уже стали основой message broker в `subprojects/tile_frontier`: mailbox для
latest-state каналов, SPSC queue для команд, payload channel для больших byte payload.

Старший/общий слой:

- `pool` - классический thread pool на `std::queue<std::function<void()>>`;
- `stack_pool` - thread pool, который размещает job-объекты в `stack_allocator`, чтобы
  уменьшить динамические аллокации;
- `atomic_pool` - более свежий pool на bounded atomic queue и `fixed_pool_mt`;
- `atomic.h` - `atomic_min/max`;
- `lock.h` - spin mutex, light spin mutex, busy-wait sleep helpers и интерфейс семафора.

### События и загрузочные стадии

- `event_consumer.h` и `event_dispatcher.h` содержат intrusive consumer-list dispatcher и
  bucket-based event dispatcher с single-thread и mutex-вариантом.
- `loader.h`/`load_stage.h` описывают цепочку стадий загрузки с прогрессом и простым
  semaphore-like ожиданием.

Старый `actor_ref` перенесён в корневой `exclude/`: в актуальном `tile_frontier`
межпоточный контракт задаёт единый broker поверх `thread::mailbox`,
`thread::spsc_queue` и `thread::payload_channel`.

### Адрес в большом мире

`chunk_address.h` хранит место как целый ключ чанка (`chunk_key`, три `int64_t`) плюс смещение
внутри чанка в `double`. Разрешение не падает с удалением от нуля, а накопление шагов идёт в
`double`: замер GN03 на 370 км — снос 2783.78 м у мировой float32, 0.36 м у плавающего начала с
float32 и порядка 10^-9 м с `double`. `rebase` заворачивает смещение внутрь чанка с округлением
вниз, `absolute_position` даёт мировое место в `double` для отчётов и сравнения далёких мест,
`chunk_offset` — смещение чанка от начала во float. Размер чанка адрес не хранит: его объявляет
владелец (поток чанков, мир физики). Этим адресом пользуются `originator`, общий поток чанков
площадок и `kinesis`.

### Поверхность в мире

`world_surface.h` описывает плоский прямоугольник в мире: точку `point(uv)`, лицевую нормаль
`normalize(cross(down, across))` и попадание луча `hit(eye, direction)` с расстоянием и uv. Луч с
обратной стороны, скользящий луч и точка за краем не попадают. Заголовок зависит только от glm,
поэтому модель выбирает им пост, а `visage` ставит на ту же поверхность окно интерфейса.

### Пространственные структуры и geometry

`geometry.h` задает dependency-free геометрические примитивы и общий контракт
`query(shape, visit)`: форма должна уметь `contains(point)` и `overlaps(aabb)`.
Поддерживаются AABB, sphere/disk, up-cylinder, ray, cylinder и OBB.

Поверх этого лежат:

- `kd_tree.h` - статическое k-d дерево над точками, рассчитанное на rebuild раз за кадр и
  запросы nearest/radius/query;
- `grid.h` - dense и hash grid с инкрементальными insert/remove/update, стабильными handles и
  единым query-контрактом;
- `aabb_tree.h` - динамический BVH для расширенных объектов с AABB, стабильными handles,
  SAH-вставкой, refit и балансировкой.

Это уже оформленный spatial toolkit для gameplay/AI/physics-like запросов без зависимости
`utils` от glm.

### Смягчение движения: easing.h

`easing.h` — header-only, состоит из двух намеренно разделённых половин, и разделение здесь несущее.

**Кривые** (весь набор с easings.net: `in`/`out`/`in_out` для sine, quad, cubic, quart, quint, expo, circ,
back, elastic, bounce плюс linear) переводят долю пройденного ВРЕМЕНИ в долю пройденного пути. Они
описывают переход из A в B за ИЗВЕСТНУЮ длительность: щелчок колеса, открытие панели, перелёт камеры к
выбранной точке. Без начала, конца и продолжительности кривая бессмысленна. Есть `enum class easing` и
`ease(kind, t)`, чтобы выбор кривой лежал в конфиге, а не в вызове конкретного имени; и `tween<T>`,
который ведёт переход и при перенацеливании на ходу берёт за новое начало ТЕКУЩЕЕ значение, а не прежнее.

**Фильтры** нужны для удерживаемого ввода — зажатой клавиши, стика, мыши. У него нет ни цели, ни
длительности, есть только скорость, которая включается и выключается; подставить в кривую нечего, кроме
выдуманного «времени с начала нажатия», и на отпускании всё равно выйдет разрыв. Здесь работают
`approach` (экспоненциальное приближение с периодом полураспада) и `smooth_damp` (критически
задемпфированная пружина с памятью скорости). Оба НЕЗАВИСИМЫ ОТ ЧАСТОТЫ КАДРОВ: наивное
`current += (target - current) * 0.2f` даёт разную плавность на 60 и 144 герцах, то есть разную игру на
разных машинах, и поймать это глазами почти невозможно.

Практическое правило: **дискретное событие с длительностью — кривая; удерживаемый ввод — фильтр.**
Смешивать их — обычная причина камеры, которая «плывёт» и не слушается. Хорошая камера пользуется обоими:
колесо зума ведёт `tween`, а газ панорамирования — `approach` (так сделано в `PF09_territory_zoning`).

Проверки в `utils_general_test`: у каждой кривой закреплены концы (`f(0)=0`, `f(1)=1`) и отсутствие NaN,
`in`/`out` одного семейства зеркальны, «мягкие» семейства монотонны, а у фильтров проверена именно
независимость от частоты кадров — одна секунда даёт `0.9375` и на 30, и на 60, и на 144 герцах.

### Наследование по иерархии и подмены: inherited.h

`inherited.h` — две мелочи, извлечённые из `PF09_territory_zoning`, где первая отвечала на «кто держит
этот район», а вторая была написана там ЧЕТЫРЕ раза подряд.

`nearest_carrier(start, missing, parent_of, carries, max_hops)` поднимается по иерархии до ближайшего
узла, который НЕСЁТ ответ. Смысл в том, что ответ несёт ровно один уровень, и не тот, на котором
спрашивают: у комнаты нет своего уровня преступности, он есть у района. Соблазн держать поле у каждого
узла и «обновлять сверху вниз» — это и есть ошибка: десять тысяч чисел, обязанных меняться вместе,
однажды разойдутся. Подъём ограничен по числу шагов: порченые данные бывают, зависший на них поток —
необязательно.

`override_table<Key, Value>` — разреженные рантайм-подмены поверх данных с диска: дверь заперли, район
отжали, титул узурпировали. Файл говорит НАЧАЛЬНОЕ состояние, игра — текущее, и второе обязано переживать
выгрузку сектора, в котором лежит первое. Отсортированный вектор, а не хеш-таблица: подмен всегда мало,
локальность лучше, а порядок обхода детерминирован — что важно, если по состоянию считается контрольная
сумма. `find` возвращает УКАЗАТЕЛЬ: «подмены нет» и «подменено значением по умолчанию» — разные
утверждения, и стирать это различие нельзя.

### Прочие структуры данных

- `list.h` - intrusive forward/ring lists и atomic stack helpers.
- Старые `double_buffer`/`interpolation_buffer`/`shared_data_system`, JSON-era
  `serializable`, сломанный `prng_string` и неиспользуемый `perf` перенесены в
  корневой `exclude/`. Активные замены — broker channels, tavl/
  `aesthetics::serial` и catalogue introspection.

## Особенности реализации

- Библиотека держит `utils` максимально низкоуровневым слоем: большинство структур
  payload-agnostic и не знают о конкретных подсистемах движка.
- Многие инструменты написаны под фиксированные бюджеты и предсказуемое поведение:
  bounded queue, preallocated mailbox slots, stack/fixed pool аллокации.
- Spatial слой намеренно не тянет glm: вектор задается шаблонным типом с `operator[]`.
- В потоковых каналах явно разделены семантики: latest-wins snapshot, reliable/lossy FIFO и
  byte payload.
- В проекте присутствует код разных поколений. Часть заголовков является рабочим
  фундаментом, часть - экспериментальными заготовками, часть - legacy после появления broker.

## Что стоит сделать дальше

1. Разнести `utils/core.h`.
   Оставить его как compatibility include, но вынести содержимое в узкие заголовки:
   `diagnostics/log.h`, `math.h`, `platform_paths.h`, `unicode.h`, `crc.h`.

2. Разделить публичный и experimental API.
   `actor_ref` и `context_stack` уже прошли аудит и перенесены в корневой `exclude/`.
   Для старых event dispatcher, части loader-слоя и похожих заготовок ещё нужно решить:
   поддерживаем, переносим в `legacy/experimental` или удаляем после миграции пользователей.

3. Оформить `thread` как отдельный набор контрактов.
   Сгруппировать актуальные broker primitives отдельно от thread pool реализаций:
   `thread/channel/*` для `mailbox/spsc_queue/byte_ring/payload_channel` и
   `thread/pool/*` для `pool/stack_pool/atomic_pool`.

4. Развивать уже перенесённый serializer по новым consumer contracts.
   Перенос из `aesthetics` выполнен: canonical codec, section composition и sinks находятся
   в `utils`; ECS-специфичные адаптеры и snapshot events остаются в `aesthetics`.
   Не открывать перенос повторно; следующие задачи — migrations и owner-level save format.

5. Сгруппировать аллокаторы по сценариям.
   Например `utils/memory/linear`, `utils/memory/pool`, `utils/memory/block`, плюс короткий
   документ "какой аллокатор брать для какого lifetime".

6. Выделить spatial слой.
   `geometry`, `kd_tree`, `grid`, `aabb_tree` уже образуют отдельный модуль. Их можно
   перенести под `utils/spatial/` и покрыть едиными тестами query-контракта.

7. Уменьшить тяжесть частых заголовков.
   `core.h` уже оставлен диагностическим входом; `type_traits.h` требует отдельного дальнейшего разбора. После разбиения
   стоит проверить include graph и сократить transitive includes для горячих библиотек.

8. Добавить/расширить тесты.
   Уже есть тесты для современных thread primitives. Дальше стоит добавить focused-тесты на
   аллокаторы, spatial query, string_pool/hash collision policy, compression roundtrip и новый
   aggregate serializer.

9. Довести контракт `file_io` до записи.
   Чтение уже возвращает `std::expected` с `read_error`; запись и append пока отвечают
   `bool` без причины, а `create_directory` может бросить исключение.

## Narrow utility headers

`core.h` is the minimal diagnostics entry point (`error.h`): `utils::error`, `critical_error`,
source location and diagnostic path formatting. Runtime logging/throw formatting is implemented
in the utils library; callers link `devils_engine::utils`. Constant evaluation still rejects fatal
invariants at compile time. Names and numeric behavior are preserved; include the facility used:

| Header | Facilities |
| --- | --- |
| `log.h` | `utils::info`, `utils::warn`, spdlog integration |
| `print.h` | print/println |
| `trace.h` | tracer |
| `numeric.h` | epsilon, min/max, scalar math, alignment and bit helpers |
| `platform.h` | app/project/cache paths and CPU name |
| `unicode.h` | cast/cast16/cast32 |
| `crc32c.h` | CRC32C overloads |
| `type_traits.h` | reflection/type/function traits; no implicit core include |

Header-only or external consumers previously relying on core's transitive includes must include
these headers explicitly. This split does not change rounding, CRC bytes, path policy, or the
existing noexcept contracts; those are separate semantic audits.
