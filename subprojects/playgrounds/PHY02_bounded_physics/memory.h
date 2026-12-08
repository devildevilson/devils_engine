#pragma once

#include <devils_engine/kinesis/runtime.h>

#include <cstddef>
#include <cstdint>

namespace devils_engine::phy02 {

struct allocation_count {
  uint64_t calls = 0;
  uint64_t bytes = 0;
};

struct allocation_sample {
  allocation_count engine;
  allocation_count jolt;
};

allocation_sample allocation_totals() noexcept;
allocation_sample allocation_delta(allocation_sample before, allocation_sample after = allocation_totals()) noexcept;
void mark_jolt_thread() noexcept;

class backend_allocations {
public:
  backend_allocations() noexcept;
  ~backend_allocations();

private:
  bool previous_;
};

// The deliberate solver exhaustion fixture must inspect Update's flags even
// when Jolt asserts on those same flags in Debug.
class expect_solver_limit {
public:
  expect_solver_limit() noexcept;
  ~expect_solver_limit();

private:
  bool previous_;
};

// kinesis::runtime плюс обработчик assert, который пропускает ожидаемое переполнение решателя.
class jolt_runtime {
public:
  jolt_runtime();
  ~jolt_runtime();
  jolt_runtime(const jolt_runtime&) = delete;
  jolt_runtime& operator=(const jolt_runtime&) = delete;

private:
  kinesis::runtime runtime_;
};

} // namespace devils_engine::phy02
