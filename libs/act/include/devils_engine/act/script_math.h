#ifndef DEVILS_ENGINE_ACT_SCRIPT_MATH_H
#define DEVILS_ENGINE_ACT_SCRIPT_MATH_H

#include <algorithm>
#include <cmath>
#include <concepts>
#include <limits>

namespace devils_script {
class system;
}

namespace devils_engine::act {
// ЗАМЕНА devils_script::system::init_math() для всего, от чего зависит мир или симуляция.
// Регистрирует тот же набор операторов и функций под теми же именами, с той же семантикой, но:
// - sin cos tan asin acos atan exp — utils::deterministic (порт musl): у init_math это std::sin и
//   прочие, а libm меняет последние биты между версиями glibc и у MSVC своя;
// - fma, mix, smoothstep собраны без FP contraction (devils_engine::options): ds собирается своими
//   флагами, и с FMA-архитектурой `a * b + c` мог бы слиться в одну инструкцию на одной машине и
//   не слиться на другой.
// Вызывать ВМЕСТО init_math, не вместе: повторная регистрация того же имени и сигнатуры — ошибка ds.
// Отличие от init_math, которое видно: эти регистрации не помечены как builtin, поэтому ds не
// сворачивает константные выражения (`2 * 3`) при компиляции — результат тот же, считается в рантайме.
// Сверка набора с ds — act_script_math_test; при обновлении devils_script сверить init_math заново.
void init_deterministic_math(devils_script::system& system);

namespace script_math {
template <std::floating_point T>
T min(const T a, const T b) noexcept {
  return std::isnan(a) || std::isnan(b) ? std::numeric_limits<T>::quiet_NaN() : std::min(a, b);
}

template <std::floating_point T>
T max(const T a, const T b) noexcept {
  return std::isnan(a) || std::isnan(b) ? std::numeric_limits<T>::quiet_NaN() : std::max(a, b);
}

template <std::floating_point T>
T mix(const T a, const T b, const T t) noexcept {
  return T(a * (1.0 - t) + b * t);
}

template <std::floating_point T>
T smoothstep(const T lo, const T hi, const T value) noexcept {
  if (value <= lo) return T(0);
  if (value >= hi) return T(1);
  const T t = std::clamp((value - lo) / (hi - lo), T(0), T(1));
  return T(t * t * (3.0 - 2.0 * t));
}
} // namespace script_math
} // namespace devils_engine::act

#endif
