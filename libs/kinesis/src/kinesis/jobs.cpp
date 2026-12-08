#include "devils_engine/kinesis/jolt/shared_jobs.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

#include "devils_engine/thread/atomic_pool.h"
#include "devils_engine/utils/error.h"

namespace devils_engine::kinesis {
namespace {

thread_local uint32_t lane = 0;

}

uint32_t job_lane() noexcept { return lane; }
void set_job_lane(const uint32_t value) noexcept { lane = value; }

shared_jobs::shared_jobs(thread::atomic_pool& pool, const uint32_t workers, const JPH::uint max_jobs,
                         const JPH::uint max_barriers)
  : JPH::JobSystemWithBarrier(max_barriers), pool_(pool), workers_(workers), ready_(max_jobs) {
  if (max_jobs == 0) utils::error{}("kinesis shared jobs: zero job capacity");
  if (workers > pool.size())
    utils::error{}("kinesis shared jobs: {} workers requested from a pool of {} threads", workers, pool.size());
  jobs_.Init(max_jobs, max_jobs);
}

shared_jobs::~shared_jobs() {
  // Насос в пуле держит this: уничтожать открытую очередь или с живыми насосами нельзя.
  if (open_ || size_ != 0 || pumps_ != 0) {
    std::fprintf(stderr, "kinesis shared jobs: destroyed while open (%d), with %zu queued jobs and %u pumps\n",
                 int(open_), size_, pumps_);
    std::abort();
  }
}

JPH::JobHandle shared_jobs::CreateJob(const char* name, const JPH::ColorArg color, const JobFunction& function,
                                      const JPH::uint32 dependencies) {
  const auto index = jobs_.ConstructObject(name, color, this, function, dependencies);
  if (index == decltype(jobs_)::cInvalidObjectIndex) {
    std::fprintf(stderr, "kinesis shared jobs: exhausted %zu job slots\n", ready_.size());
    std::abort();
  }
  auto* job = &jobs_.Get(index);
  JPH::JobHandle handle(job);
  if (dependencies == 0) QueueJob(job);
  return handle;
}

void shared_jobs::start() {
  {
    const std::lock_guard lock(mutex_);
    if (open_) utils::error{}("kinesis shared jobs: start of an open queue");
    open_ = true;
    pumps_ += workers_;
  }
  for (uint32_t i = 0; i < workers_; ++i) {
    pool_.submit([this, lane = i + 1] { pump(lane); });
  }
}

void shared_jobs::finish() {
  std::unique_lock lock(mutex_);
  open_ = false;
  changed_.notify_all();
  // Только свои насосы: чужая работа пула (сборка чанков и прочее) шаг физики не задерживает.
  changed_.wait(lock, [this] { return pumps_ == 0; });
  if (size_ != 0) utils::error{}("kinesis shared jobs: {} jobs remain queued after the step", size_);
}

void shared_jobs::FreeJob(Job* job) { jobs_.DestructObject(job); }

void shared_jobs::QueueJob(Job* job) { QueueJobs(&job, 1); }

void shared_jobs::QueueJobs(Job** jobs, const JPH::uint count) {
  if (workers_ == 0) return; // Барьер Jolt исполняет задания на вызывающем потоке.
  {
    const std::lock_guard lock(mutex_);
    if (count > ready_.size() - size_) {
      // Каждый указатель в очереди — отдельное живое задание. Производитель внутри
      // PhysicsSystem не должен ждать места в очереди.
      std::fprintf(stderr, "kinesis shared jobs: ready queue %zu + %u exceeds limit %zu\n", size_, count, ready_.size());
      std::abort();
    }
    for (JPH::uint i = 0; i < count; ++i) {
      jobs[i]->AddRef();
      ready_[(head_ + size_) % ready_.size()] = jobs[i];
      ++size_;
    }
    peak_ = std::max(peak_, size_);
  }
  changed_.notify_all();
}

void shared_jobs::pump(const uint32_t value) {
  const uint32_t previous = lane;
  lane = value;
  for (;;) {
    Job* job;
    {
      std::unique_lock lock(mutex_);
      changed_.wait(lock, [this] { return size_ != 0 || !open_; });
      if (size_ == 0) break;
      job = ready_[head_];
      head_ = (head_ + 1) % ready_.size();
      --size_;
    }
    job->Execute(); // Барьер мог уже исполнить его сам.
    job->Release();
  }
  lane = previous;
  {
    const std::lock_guard lock(mutex_);
    --pumps_;
  }
  changed_.notify_all();
}

}
