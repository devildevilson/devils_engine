#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <glm/vec3.hpp>

#include "devils_engine/kinesis/jolt_minimal.h"
#include "devils_engine/utils/chunk_address.h"

namespace devils_engine::thread {
class atomic_pool;
}

namespace devils_engine::kinesis {

class shared_jobs;
class body_registry;

// Объектный слой мира: его номер в таблице и есть `object_layer`. Имя нужно диагностикам.
struct layer {
  std::string_view name;
  uint8_t broad_phase = 0;
};

// Пара слоёв, тела которых сталкиваются. Порядок в паре не важен.
struct layer_pair {
  object_layer first;
  object_layer second;
};

// Пределы PhysicsSystem::Init. Мьютексы тел: 0 — выбор Jolt.
struct world_limits {
  uint32_t bodies = 0;
  uint32_t body_mutexes = 0;
  uint32_t body_pairs = 0;
  uint32_t contact_constraints = 0;
};

// Система отсчёта мира в большом мире: координаты мира физики отсчитываются от начала чанка
// `origin`, размер чанка `span` метров. Мир без системы отсчёта (отсек, лаборатория) живёт в
// своих координатах и адресов не знает.
struct chunk_frame {
  utils::chunk_key origin{};
  double span = 0;
};

struct world_desc {
  std::string_view name;
  std::span<const layer> layers;
  uint32_t broad_phase_layers = 1;
  std::span<const layer_pair> collisions;
  world_limits limits;
  std::optional<chunk_frame> frame;
};

// Отказ решателя за шаг: флаги, значения как у JPH::EPhysicsUpdateError.
enum class step_error : uint32_t {
  none = 0,
  manifold_cache_full = 1 << 0,
  body_pair_cache_full = 1 << 1,
  contact_constraints_full = 1 << 2,
};

// Scratch и задания одного исполнения шага. Бюджет scratch задаётся на одновременно
// исполняемые шаги, а не на мир: миры, которые шагают по очереди на одном потоке, делят один
// контекст. Переполнение scratch внутри Update — немедленная остановка с сообщением.
class step_context {
public:
  // Задания исполняет вызывающий поток.
  explicit step_context(size_t scratch_bytes);
  // Задания идут через общий пул движка: `workers` насосов плюс вызывающий поток.
  step_context(size_t scratch_bytes, thread::atomic_pool& pool, uint32_t workers);
  // Внешняя система заданий (сравнение со штатным пулом Jolt). Контекст ею не владеет.
  step_context(size_t scratch_bytes, JPH::JobSystem& external);
  ~step_context();
  step_context(const step_context&) = delete;
  step_context& operator=(const step_context&) = delete;

  // Тот же scratch для работы между шагами на этом потоке: ExtendedUpdate персонажа и прочее.
  JPH::TempAllocator& allocator() noexcept;
  size_t scratch_capacity() const noexcept;
  size_t scratch_peak() const noexcept;
  bool scratch_empty() const noexcept;
  // Очередь готовых заданий общего пула; без него — нули.
  size_t queue_peak() const noexcept;
  size_t queue_capacity() const noexcept;

private:
  friend class world;
  class scratch;

  std::unique_ptr<scratch> scratch_;
  std::unique_ptr<JPH::JobSystem> owned_jobs_;
  shared_jobs* shared_ = nullptr;
  JPH::JobSystem* jobs_ = nullptr;
};

// Один PhysicsSystem со своей таблицей слоёв. Таблицы строятся из описания до Init (фильтр
// объектного слоя против broadphase снимает копию обеих таблиц при создании). Неверное
// описание — критическая ошибка с именем мира. Деструктор убирает оставшиеся тела; рэгдоллы,
// персонажи и реестры тел, которые держат мир, должны умереть раньше него (живой персонаж или
// реестр в деструкторе — остановка с сообщением).
//
// Мир с системой отсчёта переводит адреса «ключ чанка + метры» в свои координаты и обратно и
// сдвигает начало: все тела и персонажи мира переезжают на целое число чанков, в большом мире
// ничто не двигается.
class world {
public:
  explicit world(const world_desc& desc);
  ~world();
  world(const world&) = delete;
  world& operator=(const world&) = delete;

  // Сам Jolt для потребителей, которые работают с ним напрямую.
  JPH::PhysicsSystem& system() noexcept;
  const JPH::PhysicsSystem& system() const noexcept;
  JPH::BodyInterface& bodies() noexcept;
  const JPH::BodyInterface& bodies() const noexcept;
  std::string_view name() const noexcept { return name_; }
  uint64_t steps() const noexcept { return steps_; }

  // Система отсчёта. Вызовы ниже в мире без неё — критическая ошибка.
  bool framed() const noexcept { return frame_.has_value(); }
  const chunk_frame& frame() const;
  // Координаты мира для адреса: смещение чанка от начала плюс метры внутри чанка, во float.
  glm::vec3 local(const utils::chunk_address& address) const;
  // Адрес точки мира: начало мира плюс точка, завёрнутые внутрь чанка (округление вниз).
  utils::chunk_address address(const glm::vec3& position) const;
  // Перенести начало в чанк `origin`: тела и персонажи мира сдвигаются на `-shift`, где shift —
  // смещение нового начала от прежнего (возвращается). Активность тел не меняется. Сдвиг —
  // между шагами, на потоке владельца мира.
  glm::vec3 shift_origin(const utils::chunk_key& origin);

  // Отказ решателя (переполнение пар или контактов) возвращается флагами: что делать, решает
  // вызывающий. Номер шага растёт и при отказе.
  step_error update(step_context& context, float seconds, int collision_steps);
  // То же, но отказ — критическая ошибка с именем мира и номером шага.
  void step(step_context& context, float seconds, int collision_steps);

private:
  friend class character;
  friend class body_registry;
  struct state;

  void attach(JPH::CharacterVirtual* character);
  void detach(JPH::CharacterVirtual* character) noexcept;

  std::string name_;
  std::optional<chunk_frame> frame_;
  std::vector<JPH::CharacterVirtual*> characters_;
  std::unique_ptr<state> state_;
  uint64_t steps_ = 0;
  uint32_t registries_ = 0;
};

}
