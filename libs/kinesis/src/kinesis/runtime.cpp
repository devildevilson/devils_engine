#include "devils_engine/kinesis/runtime.h"

#include <atomic>
#include <cstdarg>
#include <cstdio>

#include <Jolt/Jolt.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/Memory.h>
#include <Jolt/RegisterTypes.h>

#include "devils_engine/utils/error.h"

namespace devils_engine::kinesis {
namespace {

struct counters {
  std::atomic<uint64_t> calls{0};
  std::atomic<uint64_t> bytes{0};

  void add(const size_t size) noexcept {
    calls.fetch_add(1, std::memory_order_relaxed);
    bytes.fetch_add(size, std::memory_order_relaxed);
  }
};

constinit counters allocations;
JPH::AllocateFunction default_allocate = nullptr;
JPH::ReallocateFunction default_reallocate = nullptr;
JPH::AlignedAllocateFunction default_aligned_allocate = nullptr;

void* allocate(const size_t size) {
  allocations.add(size);
  return default_allocate(size);
}

void* reallocate(void* pointer, const size_t previous, const size_t size) {
  allocations.add(size);
  return default_reallocate(pointer, previous, size);
}

void* allocate_aligned(const size_t size, const size_t alignment) {
  allocations.add(size);
  return default_aligned_allocate(size, alignment);
}

void trace(const char* format, ...) {
  std::va_list args;
  va_start(args, format);
  std::vfprintf(stderr, format, args);
  va_end(args);
  std::fputc('\n', stderr);
}

#ifdef JPH_ENABLE_ASSERTS
bool assertion_failed(const char* expression, const char* message, const char* file, const JPH::uint line) {
  std::fprintf(stderr, "%s:%u: Jolt assertion `%s`: %s\n", file, line, expression, message ? message : "");
  return true;
}
#endif

}

runtime::runtime() {
  if (JPH::Factory::sInstance != nullptr) utils::error{}("kinesis runtime: a Jolt factory already exists in this process");
  JPH::RegisterDefaultAllocator();
  default_allocate = JPH::Allocate;
  default_reallocate = JPH::Reallocate;
  default_aligned_allocate = JPH::AlignedAllocate;
  JPH::Allocate = allocate;
  JPH::Reallocate = reallocate;
  JPH::AlignedAllocate = allocate_aligned;
  JPH::Trace = trace;
#ifdef JPH_ENABLE_ASSERTS
  JPH::AssertFailed = assertion_failed;
#endif
  JPH::Factory::sInstance = new JPH::Factory;
  JPH::RegisterTypes();
}

runtime::~runtime() {
  JPH::UnregisterTypes();
  delete JPH::Factory::sInstance;
  JPH::Factory::sInstance = nullptr;
  JPH::Trace = nullptr;
#ifdef JPH_ENABLE_ASSERTS
  JPH::AssertFailed = nullptr;
#endif
  JPH::Allocate = default_allocate;
  JPH::Reallocate = default_reallocate;
  JPH::AlignedAllocate = default_aligned_allocate;
}

allocation_count jolt_allocations() noexcept {
  return {allocations.calls.load(std::memory_order_relaxed), allocations.bytes.load(std::memory_order_relaxed)};
}

}
