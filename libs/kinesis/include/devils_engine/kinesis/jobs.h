#pragma once

#include <cstdint>

namespace devils_engine::kinesis {

// Номер исполнителя заданий шага: 0 — поток, который шагает мир, 1..workers — насосы
// `shared_jobs` (kinesis/jolt/shared_jobs.h). По нему слушатель контактов выбирает свою полосу
// без блокировки.
uint32_t job_lane() noexcept;
// Для внешней системы заданий (штатный пул Jolt): задать номер потоку при его запуске.
void set_job_lane(uint32_t lane) noexcept;

}
