#pragma once

#include <algorithm>

#include <devils_script/system.h>

#include "devils_engine/utils/deterministic_math.h"

// Математика generation programs регистрируется одинаково у VM и транслятора GLSL.
// Pow отсутствует в базовом наборе DS; это обычная формула, не повод делать native tool мира.
// Трансцендентные функции — utils::deterministic, не std: libm меняет последние биты между
// версиями glibc и у MSVC своя, а мир обязан совпасть у клиента и сервера на любых системах.
namespace devils_engine::originator::detail {
namespace det = utils::deterministic;
// DS 2.1 caps a region at 32 simultaneously live columns of numbers, integers or predicates.
inline constexpr size_t batch_column_bytes = 32 * devils_script::script_container::max_independent_batch_size *
  std::max(sizeof(devils_script::script_float_t), sizeof(devils_script::script_int_t));
inline double script_power(const double value, const double exponent) noexcept { return det::pow(value, exponent); }
inline double script_atan2(const double y, const double x) noexcept { return det::atan2(y, x); }
inline void add_generation_math(devils_script::system& system) {
  system.register_batch_function<&script_power>("pow");
  system.register_batch_function<&script_atan2>("atan");
}
} // namespace devils_engine::originator::detail
