#pragma once

#include <cstdint>

namespace devils_engine::kinesis {

struct allocation_count {
  uint64_t calls = 0;
  uint64_t bytes = 0;
};

// Владелец Jolt на процесс: распределитель, Factory, реестр типов, Trace и обработчик assert.
// Один на процесс; живёт дольше всех миров, форм и фоновых заданий, которые готовят формы.
// Второй экземпляр — критическая ошибка. Свой AssertFailed потребитель ставит после
// конструктора; деструктор снимает оба обработчика.
class runtime {
public:
  runtime();
  ~runtime();
  runtime(const runtime&) = delete;
  runtime& operator=(const runtime&) = delete;
};

// Вызовы распределителя Jolt (Allocate, Reallocate, AlignedAllocate) с первого `runtime`.
// Освобождения не считаются: это счётчик выделений, а не занятая память.
allocation_count jolt_allocations() noexcept;

}
