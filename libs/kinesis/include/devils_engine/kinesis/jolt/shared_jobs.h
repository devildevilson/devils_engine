#pragma once

// Переходник с Jolt: подключает Jolt, потребитель линкует Jolt::Jolt сам.

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

#include <Jolt/Jolt.h>
#include <Jolt/Core/FixedSizeFreeList.h>
#include <Jolt/Core/JobSystemWithBarrier.h>

#include "devils_engine/kinesis/jobs.h"

namespace devils_engine::thread {
class atomic_pool;
}

namespace devils_engine::kinesis {

// Задания Jolt через общий `thread::atomic_pool` движка, без своего скрытого пула.
// На время шага в пул уходят `workers` насосов; они разбирают ограниченную очередь готовых
// заданий, а барьер Jolt сам исполняет задания на вызывающем потоке. Ёмкость заданий и очереди
// объявлена: переполнение внутри Update — немедленная остановка с сообщением (сквозь код Jolt
// исключения не проходят). `finish` ждёт только свои насосы, а не всю работу пула.
class shared_jobs final : public JPH::JobSystemWithBarrier {
public:
  shared_jobs(thread::atomic_pool& pool, uint32_t workers, JPH::uint max_jobs, JPH::uint max_barriers);
  ~shared_jobs() override;

  int GetMaxConcurrency() const override { return int(workers_) + 1; }
  JPH::JobHandle CreateJob(const char* name, JPH::ColorArg color, const JobFunction& function,
                           JPH::uint32 dependencies) override;

  // Открыть очередь и отдать насосы в пул; закрыть и дождаться насосов. Вызывает поток шага.
  void start();
  void finish();

  size_t peak() const noexcept { return peak_; }
  size_t capacity() const noexcept { return ready_.size(); }
  uint32_t workers() const noexcept { return workers_; }

protected:
  void FreeJob(Job* job) override;
  void QueueJob(Job* job) override;
  void QueueJobs(Job** jobs, JPH::uint count) override;

private:
  void pump(uint32_t lane);

  thread::atomic_pool& pool_;
  uint32_t workers_;
  JPH::FixedSizeFreeList<Job> jobs_;
  std::vector<Job*> ready_;
  size_t head_ = 0;
  size_t size_ = 0;
  size_t peak_ = 0;
  uint32_t pumps_ = 0; // Отданы в пул и ещё не вышли.
  bool open_ = false;
  std::mutex mutex_;
  std::condition_variable changed_;
};

}
