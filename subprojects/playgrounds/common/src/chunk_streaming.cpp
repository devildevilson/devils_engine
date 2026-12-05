#include "devils_engine/playground/chunk_streaming.h"

#include <chrono>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iterator>
#include <tuple>

#include "devils_engine/utils/core.h"

#if defined(__linux__)
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace devils_engine::gn03 {

namespace {

// Состояние чанка в глазах стримера. Присутствие («лежит в арене») от «посчитан» отделено
// намеренно: между ними чанк может не поместиться в арену, и тогда его надо считать заново.
enum class chunk_state : uint8_t { pending, in_flight, ready, present };

uint64_t mix(uint64_t value) noexcept {
  value += 0x9e3779b97f4a7c15ull;
  value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ull;
  value = (value ^ (value >> 27)) * 0x94d049bb133111ebull;
  return value ^ (value >> 31);
}

int64_t squared_distance(const originator::chunk_key& a, const originator::chunk_key& b) noexcept {
  const int64_t dx = a.x - b.x;
  const int64_t dy = a.y - b.y;
  const int64_t dz = a.z - b.z;
  return dx * dx + dy * dy + dz * dz;
}

} // namespace

void rebase(local_frame& frame, const double span) noexcept {
  if (span <= 0.0) {
    return;
  }
  std::array<double*, 3> local{&frame.position.x, &frame.position.y, &frame.position.z};
  std::array<int64_t*, 3> key{&frame.key.x, &frame.key.y, &frame.key.z};
  for (uint32_t axis = 0; axis < 3; ++axis) {
    const double value = *local[axis];
    const int64_t steps = int64_t(std::floor(value / span));
    if (steps == 0) {
      continue;
    }
    *key[axis] += steps;
    // Вычитание ЦЕЛОГО числа размеров чанка: в double оно точно, пока и `span`, и произведение
    // представимы, поэтому перенос не вносит своей ошибки поверх накопленной.
    *local[axis] = value - double(steps) * span;
  }
}

glm::dvec3 absolute_position(const local_frame& frame, const double span) noexcept {
  return glm::dvec3(double(frame.key.x) * span + frame.position.x,
                    double(frame.key.y) * span + frame.position.y,
                    double(frame.key.z) * span + frame.position.z);
}

glm::vec3 chunk_offset(const originator::chunk_key& key, const originator::chunk_key& origin,
                       const double span) noexcept {
  return glm::vec3(float(double(key.x - origin.x) * span), float(double(key.y - origin.y) * span),
                   float(double(key.z - origin.z) * span));
}

bool chunk_window::contains(const originator::chunk_key& key) const noexcept {
  return std::abs(key.x - centre.x) <= horizontal_radius && std::abs(key.z - centre.z) <= horizontal_radius &&
         std::abs(key.y - centre.y) <= vertical_radius;
}

size_t chunk_window::volume() const noexcept {
  const int64_t side = horizontal_radius * 2 + 1;
  const int64_t layers = vertical_radius * 2 + 1;
  return size_t(std::max<int64_t>(side * side * layers, 0));
}

uint32_t prop_spin_bits(const originator::chunk_key& key, const uint32_t origin) noexcept {
  const uint64_t hashed = mix(uint64_t(key.x) ^ mix(uint64_t(key.y) ^ mix(uint64_t(key.z) ^ mix(origin))));
  return uint32_t(hashed >> 40) & 0xffu;
}

size_t chunk_key_hash::operator()(const originator::chunk_key& key) const noexcept {
  return size_t(mix(uint64_t(key.x) ^ mix(uint64_t(key.y) ^ mix(uint64_t(key.z)))));
}

size_t chunk_streamer::key_hash::operator()(const originator::chunk_key& key) const noexcept {
  return chunk_key_hash{}(key);
}

chunk_streamer::chunk_streamer(generator_factory factory, const size_t worker_count, chunk_prefetcher prefetcher) :
  factory_(std::move(factory)), prefetcher_(std::move(prefetcher)) {
  if (!factory_) {
    utils::error{}("GN03 streamer needs a generator factory");
  }
  const size_t workers = std::max<size_t>(worker_count, 1);
  workers_.reserve(workers);
  for (size_t i = 0; i < workers; ++i) {
    workers_.emplace_back([this] { worker_loop(); });
  }
}

chunk_streamer::~chunk_streamer() {
  {
    const std::lock_guard lock(mutex_);
    stopping_ = true;
  }
  wake_.notify_all();
  for (auto& worker : workers_) {
    if (worker.joinable()) {
      worker.join();
    }
  }
}

void chunk_streamer::set_window(const chunk_window& window) {
  std::vector<originator::chunk_key> wanted;
  wanted.reserve(window.volume());
  for (int64_t y = window.centre.y - window.vertical_radius; y <= window.centre.y + window.vertical_radius; ++y) {
    for (int64_t z = window.centre.z - window.horizontal_radius; z <= window.centre.z + window.horizontal_radius; ++z) {
      for (int64_t x = window.centre.x - window.horizontal_radius; x <= window.centre.x + window.horizontal_radius;
           ++x) {
        wanted.push_back(originator::chunk_key{x, y, z});
      }
    }
  }

  const std::lock_guard lock(mutex_);
  window_ = window;

  // Что вышло за окно. Считающийся чанк не отзывается: он всё равно досчитается, а на выходе
  // проверит окно ещё раз — прерывать работу в середине дороже, чем выбросить готовый результат.
  for (auto it = state_.begin(); it != state_.end();) {
    if (window_.contains(it->first)) {
      ++it;
      continue;
    }
    const auto state = chunk_state(it->second);
    if (state == chunk_state::in_flight) {
      ++it;
      continue;
    }
    if (state == chunk_state::present || state == chunk_state::ready) {
      evicted_.push_back(it->first);
      if (state == chunk_state::present) {
        --present_;
      }
    }
    it = state_.erase(it);
  }

  // Готовые, но ещё не забранные результаты вне окна тоже выбрасываются: они уже устарели.
  for (auto it = ready_.begin(); it != ready_.end();) {
    it = window_.contains(it->key) ? std::next(it) : ready_.erase(it);
  }

  // ОЧЕРЕДЬ ПЕРЕСОБИРАЕТСЯ ЦЕЛИКОМ, и вернуть в неё надо не только новые чанки, но и те, что ЖДАЛИ
  // своей очереди в прошлом окне.
  //
  // Здесь был баг, и симптом у него был точный: при перемещении часть чанков не появлялась никогда, а
  // если улететь и вернуться — появлялась. Причина в том, что `pending_` очищался, а `state_` помнил
  // чанк как «в очереди», поэтому проверка «его ещё нет в state_» такой чанк ПРОПУСКАЛА: он оставался
  // помеченным как ждущий, но ни в одной очереди не лежал, и его никто больше не просил. Отлёт же
  // выбрасывал его из `state_` (он выходил за окно), и на возврате он заводился заново — отсюда и
  // «вернуться помогает».
  pending_.clear();
  for (const auto& key : wanted) {
    const auto found = state_.find(key);
    if (found == state_.end()) {
      pending_.push_back(key);
      state_[key] = uint8_t(chunk_state::pending);
      continue;
    }
    if (chunk_state(found->second) == chunk_state::pending) {
      pending_.push_back(key); // всё ещё нужен и всё ещё не посчитан
    }
  }

  // Ближний — в конец: рабочий поток забирает с конца, значит первым считается тот чанк, который
  // наблюдатель уже почти видит.
  const auto centre = window_.centre;
  std::sort(pending_.begin(), pending_.end(),
            [centre](const originator::chunk_key& a, const originator::chunk_key& b) {
              const int64_t first = squared_distance(a, centre);
              const int64_t second = squared_distance(b, centre);
              if (first != second) {
                return first > second;
              }
              // Устойчивый порядок при равном расстоянии: иначе набор чанков зависел бы от того,
              // как лёг std::sort, и один и тот же полёт камеры давал бы разную очередь.
              return std::tie(a.y, a.z, a.x) > std::tie(b.y, b.z, b.x);
            });

  wake_.notify_all();
}

void chunk_streamer::set_prefetch(const std::vector<originator::chunk_key>& keys) {
  if (!prefetcher_) return;
  {
    const std::lock_guard lock(mutex_);
    prefetch_.clear();
    // Помнить подготовленное вечно незачем: повтор — это попадания в кэш производителей.
    if (prefetched_.size() > 65536) prefetched_.clear();
    for (auto it = keys.rbegin(); it != keys.rend(); ++it) {
      if (!prefetched_.contains(*it) && !state_.contains(*it)) prefetch_.push_back(*it);
    }
  }
  wake_.notify_all();
}

bool chunk_streamer::next_request(originator::chunk_key& key, bool& prefetch, std::function<void()>& task) {
  std::unique_lock lock(mutex_);
  wake_.wait(lock, [this] { return stopping_ || !tasks_.empty() || !pending_.empty() || !prefetch_.empty(); });
  if (stopping_) {
    return false;
  }
  if (!tasks_.empty()) {
    task = std::move(tasks_.front());
    tasks_.pop_front();
    return true;
  }
  if (pending_.empty()) {
    key = prefetch_.back();
    prefetch_.pop_back();
    prefetched_[key] = 1;
    prefetch = true;
    return true;
  }
  prefetch = false;
  key = pending_.back();
  pending_.pop_back();
  state_[key] = uint8_t(chunk_state::in_flight);
  ++in_flight_;
  return true;
}

void chunk_streamer::worker_loop() {
#if defined(__linux__)
  // Генерация — фоновая работа: её потоки уступают главному (ввод, кадр). Без этого при всех ядрах в
  // генерации кадр ждал планировщика и выходил за 16.6 мс. Неудача (нет прав) — не ошибка.
  setpriority(PRIO_PROCESS, pid_t(syscall(SYS_gettid)), 10);
#endif
  // Тело генерации создаётся ВНУТРИ потока: у пайплайна свои буферы, у хоста скриптов свой
  // sol::state, и оба живут ровно столько, сколько живёт поток.
  chunk_generator generate;
  {
    const std::lock_guard lock(mutex_);
    generate = factory_();
  }
  if (!generate) {
    utils::error{}("GN03 streamer got an empty generator from the factory");
  }

  originator::chunk_key key{};
  chunk_mesh mesh;
  bool prefetch = false;
  std::function<void()> task;
  while (next_request(key, prefetch, task)) {
    if (task) {
      task();
      task = {};
      continue;
    }
    if (prefetch) {
      const auto started = std::chrono::steady_clock::now();
      prefetcher_(key);
      const double milliseconds =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
      const std::lock_guard lock(mutex_);
      ++totals_.prefetched;
      totals_.prefetch_milliseconds += milliseconds;
      continue;
    }
    mesh.vertices.clear();
    mesh.key = key;
    mesh.deliver = {};
    generate(key, mesh);

    const std::lock_guard lock(mutex_);
    --in_flight_;
    ++totals_.generated;
    const double milliseconds = mesh.field_milliseconds + mesh.surface_milliseconds;
    totals_.last_milliseconds = milliseconds;
    totals_.total_milliseconds += milliseconds;
    totals_.largest_chunk_vertices = std::max(totals_.largest_chunk_vertices, mesh.vertices.size());

    if (!window_.contains(key)) {
      state_.erase(key); // окно ушло, пока чанк считался
      continue;
    }
    state_[key] = uint8_t(chunk_state::ready);
    ready_.push_back(std::move(mesh));
    mesh = chunk_mesh{};
  }
}

void chunk_streamer::submit(std::function<void()> task) {
  {
    const std::lock_guard lock(mutex_);
    tasks_.push_back(std::move(task));
  }
  wake_.notify_one();
}

bool chunk_streamer::present(const originator::chunk_key& key) const {
  const std::lock_guard lock(mutex_);
  const auto found = state_.find(key);
  return found != state_.end() && chunk_state(found->second) == chunk_state::present;
}

bool chunk_streamer::pop_ready(chunk_mesh& out) {
  {
    const std::lock_guard lock(mutex_);
    if (ready_.empty()) {
      return false;
    }
    out = std::move(ready_.front());
    ready_.pop_front();
    const auto found = state_.find(out.key);
    if (found != state_.end()) {
      found->second = uint8_t(chunk_state::present);
      ++present_;
    }
  }
  if (out.deliver) {
    auto deliver = std::move(out.deliver);
    out.deliver = {};
    deliver();
  }
  return true;
}

std::vector<originator::chunk_key> chunk_streamer::take_evicted() {
  const std::lock_guard lock(mutex_);
  std::vector<originator::chunk_key> taken;
  taken.swap(evicted_);
  return taken;
}

void chunk_streamer::forget(const originator::chunk_key& key) {
  const std::lock_guard lock(mutex_);
  const auto found = state_.find(key);
  if (found == state_.end()) {
    return;
  }
  if (chunk_state(found->second) == chunk_state::present) {
    --present_;
  }
  state_.erase(found);
  if (window_.contains(key)) {
    pending_.push_back(key);
    state_[key] = uint8_t(chunk_state::pending);
    // РАЗБУДИТЬ ОБЯЗАТЕЛЬНО. Это второй источник того же симптома, что и потерянная очередь: если
    // рабочие потоки уже спят (очередь была пуста), возвращённый чанк лежит в ней незамеченным до
    // следующей смены окна — то есть до того, как камера перейдёт в другой чанк. Снаружи это
    // выглядит так же: чанка нет, а «улететь и вернуться» помогает.
    wake_.notify_one();
  }
}

streamer_stats chunk_streamer::stats() const {
  const std::lock_guard lock(mutex_);
  streamer_stats result = totals_;
  result.pending = pending_.size();
  result.in_flight = in_flight_;
  result.present = present_;
  return result;
}

size_t vertex_arena::key_hash::operator()(const originator::chunk_key& key) const noexcept {
  return chunk_key_hash{}(key);
}

vertex_arena::vertex_arena(const size_t capacity, const size_t granularity, const size_t retirement_frames,
                           const size_t scrub_budget) :
  capacity_(capacity), granularity_(std::max<size_t>(granularity, 3)), retirement_frames_(retirement_frames),
  scrub_budget_(std::max<size_t>(scrub_budget, 3)) {
  // Гранулярность кратна трём, потому что единица геометрии — треугольник: отрезок, не кратный
  // трём, разрезал бы треугольник между чанками, и в дырке появился бы треугольник из чужих вершин.
  granularity_ = (granularity_ + 2) / 3 * 3;
  mirror_.assign(capacity_, gpu_vertex{});

  // Слоты выдаются с конца списка, поэтому первый чанк получает нулевой: у пустой арены таблица
  // смещений заполняется с начала, и смотреть её в отладчике проще.
  free_slots_.reserve(max_chunk_slots);
  for (size_t i = max_chunk_slots; i > 0; --i) {
    free_slots_.push_back(uint32_t(i - 1));
  }
}

size_t vertex_arena::rounded(const size_t count) const noexcept {
  return (count + granularity_ - 1) / granularity_ * granularity_;
}

void vertex_arena::recompute_high_water() noexcept {
  size_t water = 0;
  for (const auto& [key, held] : blocks_) {
    water = std::max(water, held.region.first + held.region.count);
  }
  high_water_ = water;
}

bool vertex_arena::insert(const originator::chunk_key& key, const std::span<const gpu_vertex> vertices) {
  if (blocks_.find(key) != blocks_.end()) {
    remove(key);
  }
  if (vertices.empty()) {
    return true; // пустой чанк занимает ноль байт и остаётся отсутствующим в арене
  }
  if (free_slots_.empty()) {
    return false; // слоты таблицы смещений кончились: это тот же отказ, что и «нет места»
  }

  const size_t needed = rounded(vertices.size());
  block chosen{0, 0};

  // Лучшая подходящая дырка, а не первая: при первой подходящей крупные дырки крошатся мелкими
  // чанками, и арена перестаёт принимать большие через несколько минут полёта.
  size_t best = free_list_.size();
  for (size_t i = 0; i < free_list_.size(); ++i) {
    if (free_list_[i].count < needed) {
      continue;
    }
    if (best == free_list_.size() || free_list_[i].count < free_list_[best].count) {
      best = i;
    }
  }

  if (best != free_list_.size()) {
    chosen = block{free_list_[best].first, needed};
    const size_t remainder = free_list_[best].count - needed;
    if (remainder == 0) {
      free_list_.erase(free_list_.begin() + std::ptrdiff_t(best));
    } else {
      free_list_[best] = block{free_list_[best].first + needed, remainder};
    }
  } else if (top_ + needed <= capacity_) {
    chosen = block{top_, needed};
    top_ += needed;
  } else {
    return false;
  }

  const uint32_t slot = free_slots_.back();
  free_slots_.pop_back();

  std::memcpy(mirror_.data() + chosen.first, vertices.data(), vertices.size() * sizeof(gpu_vertex));
  // Номер слота проставляется каждой вершине здесь: до вставки геометрия своего слота не знает, а
  // копирование всё равно идёт, поэтому лишнего обхода не появляется.
  for (size_t i = 0; i < vertices.size(); ++i) {
    mirror_[chosen.first + i].chunk = uint16_t(slot);
  }
  if (needed > vertices.size()) {
    // `fill_n` нулевой вершиной, а не `memset`: у `gpu_vertex` есть инициализаторы по умолчанию,
    // поэтому тип не тривиально конструируем и побайтовая очистка — ворнинг компилятора. Результат
    // тот же (вершина целиком из нулей), а сказано это через сам тип.
    std::fill_n(mirror_.data() + chosen.first + vertices.size(), needed - vertices.size(), gpu_vertex{});
  }
  dirty_.push_back(chosen);

  blocks_[key] = entry{chosen, slot};
  live_.push_back(live_chunk{key, slot});
  // Учёт идёт по ВЫДАННЫМ вершинам, а не по занятым геометрией: занятость арены — это про место,
  // а место занимает отрезок целиком, вместе с округлением до гранулярности.
  used_ += chosen.count;
  high_water_ = std::max(high_water_, chosen.first + chosen.count);
  return true;
}

size_t vertex_arena::remove(const originator::chunk_key& key) {
  const auto found = blocks_.find(key);
  if (found == blocks_.end()) {
    return 0;
  }
  const block region = found->second.region;
  const uint32_t slot = found->second.slot;
  used_ = used_ > region.count ? used_ - region.count : 0;
  blocks_.erase(found);

  // ЧАНК ИСЧЕЗАЕТ ЗДЕСЬ, и стоит это одну строку списка живых: таблица смещений пишется целиком
  // каждый кадр, а строка мёртвого слота получает ноль в `w`, и шейдер схлопывает её вершины в
  // точку. Ни одного байта арены при этом не пишется.
  //
  // Раньше на этом месте стояло обнуление всего отрезка — 384 килобайта на чанк в зеркало и столько
  // же на устройство, при том что окно на шаге в сторону выбрасывает сразу сорок пять чанков.
  for (auto it = live_.begin(); it != live_.end(); ++it) {
    if (it->key == key) {
      *it = live_.back();
      live_.pop_back();
      break;
    }
  }

  // Слот и место возвращаются ПОЗЖЕ и только вместе, и обнуление здесь нужно ровно для этого: пока в
  // арене лежат вершины с этим слотом, отдать слот новому чанку значило бы подарить ему чужие
  // треугольники. Оттирается отрезок ПО БЮДЖЕТУ (см. advance_frame), потому что цена выгрузки обязана
  // быть ценой КАДРА, а не размером окна.
  scrubbing_.push_back(scrubbing{region, slot, 0});
  recompute_high_water();
  return region.count;
}

void vertex_arena::advance_frame() {
  // ОБТИРКА ПО БЮДЖЕТУ. Отрезки выгруженных чанков обнуляются понемногу: чанк с экрана уже исчез
  // (его строки нет среди живых), и обнуление нужно только затем, чтобы вернуть слот и место. Бюджет
  // превращает цену выгрузки из «сколько чанков выбросило окно» в «сколько названо на кадр».
  size_t budget = scrub_budget_;
  for (auto it = scrubbing_.begin(); it != scrubbing_.end() && budget != 0;) {
    const size_t left = it->region.count - it->done;
    const size_t taken = std::min(left, budget);
    if (taken != 0) {
      // Вырожденный треугольник — три совпавшие вершины. Нулевая вершина именно такова, и
      // растеризатор отбрасывает её по нулевой площади.
      std::fill_n(mirror_.data() + it->region.first + it->done, taken, gpu_vertex{});
      dirty_.push_back(block{it->region.first + it->done, taken});
      it->done += taken;
      budget -= taken;
    }
    if (it->done < it->region.count) {
      break; // бюджет кончился на середине отрезка: остальное — следующему кадру
    }
    retiring_.push_back(retiring{it->region, it->slot, retirement_frames_});
    it = scrubbing_.erase(it);
  }

  for (auto it = retiring_.begin(); it != retiring_.end();) {
    if (it->frames_left > 0) {
      --it->frames_left;
      ++it;
      continue;
    }

    // Отрезок оттёрт, кадры в полёте дожили: место и слот возвращаются в оборот ВМЕСТЕ. Порознь их
    // разделять нельзя — слот без места означал бы, что новый чанк получит номер, по которому в
    // арене ещё лежат чужие вершины.
    free_list_.push_back(it->region);
    free_slots_.push_back(it->slot);
    it = retiring_.erase(it);
  }

  // Склейка соседних дырок. Без неё арена дробится: чанк уходит и приходит десятки раз за полёт, и
  // каждый раз оставляет отрезок своего размера.
  if (free_list_.size() > 1) {
    std::sort(free_list_.begin(), free_list_.end(),
              [](const block& a, const block& b) { return a.first < b.first; });
    std::vector<block> merged;
    merged.reserve(free_list_.size());
    for (const auto& region : free_list_) {
      if (!merged.empty() && merged.back().first + merged.back().count == region.first) {
        merged.back().count += region.count;
        continue;
      }
      merged.push_back(region);
    }
    // Дырка, доросшая до вершины арены, возвращает границу выдачи: иначе арена «кончается», хотя в
    // ней пусто.
    if (!merged.empty() && merged.back().first + merged.back().count == top_) {
      top_ = merged.back().first;
      merged.pop_back();
    }
    free_list_ = std::move(merged);
  }
}

size_t vertex_arena::hole_vertices() const noexcept {
  size_t total = 0;
  for (const auto& region : free_list_) {
    total += region.count;
  }
  for (const auto& region : retiring_) {
    total += region.region.count;
  }
  for (const auto& region : scrubbing_) {
    total += region.region.count;
  }
  return total;
}

size_t vertex_arena::scrub_backlog() const noexcept {
  size_t total = 0;
  for (const auto& region : scrubbing_) {
    total += region.region.count - region.done;
  }
  return total;
}

std::vector<vertex_arena::block> vertex_arena::take_dirty() {
  std::vector<block> taken;
  taken.swap(dirty_);
  return taken;
}

} // namespace devils_engine::gn03
