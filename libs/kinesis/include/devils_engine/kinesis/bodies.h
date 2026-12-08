#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

#include <glm/gtc/quaternion.hpp>
#include <glm/vec3.hpp>

#include "devils_engine/kinesis/jolt_minimal.h"

namespace devils_engine::kinesis {

class world;

// Номер тела Jolt (индекс и последовательность, как JPH::BodyID). Пустой — 0xffffffff.
struct body_id {
  uint32_t value = 0xffffffff;
  bool valid() const noexcept { return value != 0xffffffff; }
  friend bool operator==(body_id, body_id) = default;
};

// Как тело движется; значения как у JPH::EMotionType.
enum class motion : uint8_t { fixed, kinematic, dynamic };

// Ручка тела реестра: место в младших 32 битах (с единицы), поколение места в старших, плюс
// метка реестра. Ручка переиспользованного места или чужого реестра не находит тела.
struct body_handle {
  uint64_t key = 0;
  uint64_t owner = 0;
  explicit operator bool() const noexcept { return key != 0; }
  friend bool operator==(const body_handle&, const body_handle&) = default;
};

// Как тело проходит шаг; значения как у JPH::EMotionQuality. `linear_cast` не даёт быстрому
// телу проскочить тонкую стену за шаг.
enum class motion_quality : uint8_t { discrete, linear_cast };

struct body_desc {
  shape_ref shape;
  glm::vec3 position{0};
  glm::quat rotation = glm::quat::wxyz(1, 0, 0, 0);
  float friction = .2f; // как по умолчанию у Jolt
  // Масса в кг; 0 — из плотности формы. С заданной массой инерция считается по форме.
  float mass = 0;
  object_layer layer = 0;
  motion kind = motion::dynamic;
  motion_quality quality = motion_quality::discrete;
  bool allow_sleep = true;
};

// Места реестра и очередь команд публикации. Всё выделяется в конструкторе.
struct registry_limits {
  uint32_t bodies = 0;
  uint32_t commands = 0;
};

enum class body_status { ok, command_capacity, body_capacity, stale };

struct body_admission {
  body_status status = body_status::ok;
  body_handle handle;
};

// Ограниченный реестр тел мира с поколениями (из PHY02). Тело сначала встаёт в очередь
// (`queue` сразу выдаёт ручку), а в мир попадает пакетом в `publish` — между шагами. Удаление
// освобождает место и поднимает его поколение; место с последним поколением выходит из оборота.
// Отказ ёмкости — статус: решает вызывающий. Пользовательские данные тела Jolt — ключ ручки.
//
// Номер тела Jolt переводится в ручку через обратную таблицу по индексу тела (`resolve`).
// Реестр держит мир и должен умереть раньше него; его деструктор убирает опубликованные тела.
// Тела, созданные мимо реестра (куклы, чанки), реестр не видит.
class body_registry {
public:
  body_registry(world& space, const registry_limits& limits);
  ~body_registry();
  body_registry(const body_registry&) = delete;
  body_registry& operator=(const body_registry&) = delete;

  // Встать в очередь публикации. Без места в очереди или в реестре — отказ и пустая ручка.
  body_admission queue(const body_desc& desc);
  // Создать тела очереди и добавить пакетом, активными. Мир без места под тела — отказ
  // `body_capacity`, созданные этим вызовом тела уничтожаются, очередь остаётся.
  body_status publish();
  // Убрать тело из очереди или из мира. Ручка без тела — `stale`.
  body_status remove(body_handle handle);

  bool queued(body_handle handle) const noexcept;
  bool published(body_handle handle) const noexcept;
  // Номер опубликованного тела; иначе пустой.
  body_id id(body_handle handle) const noexcept;
  // Ручка опубликованного тела по номеру Jolt; чужое или снятое тело — пустая ручка.
  body_handle resolve(body_id id) const noexcept;
  // Ручка опубликованного тела на месте `slot` (0..capacity-1); иначе пустая. Обход по порядку
  // мест — детерминированный порядок, не зависящий от номеров Jolt.
  body_handle at(uint32_t slot) const noexcept;

  // Метка реестра в его ручках.
  uint64_t owner() const noexcept;
  uint32_t capacity() const noexcept;
  size_t live() const noexcept;
  size_t body_peak() const noexcept;
  size_t command_peak() const noexcept;
  // Память, занятая реестром заранее.
  size_t reserved_bytes() const noexcept;

private:
  struct state;

  world& world_;
  std::unique_ptr<state> state_;
};

}
