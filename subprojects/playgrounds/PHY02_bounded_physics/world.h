#pragma once

#include "contacts.h"

#include <Jolt/Jolt.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseQuery.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <devils_engine/kinesis/bodies.h>
#include <devils_engine/kinesis/jolt/convert.h>
#include <devils_engine/kinesis/jolt/shared_jobs.h>
#include <devils_engine/kinesis/world.h>
#include <devils_engine/thread/atomic_pool.h>

#include <chrono>
#include <memory>

namespace devils_engine::phy02 {

constexpr JPH::ObjectLayer fixed_layer = 0;
constexpr JPH::ObjectLayer dynamic_layer = 1;
constexpr kinesis::layer world_layers[] = {{"fixed", 0}, {"dynamic", 1}};
constexpr kinesis::layer_pair world_collisions[] = {{fixed_layer, dynamic_layer}, {dynamic_layer, dynamic_layer}};

// Место реестра в младших битах ключа, поколение в старших (kinesis::body_registry).
using body_handle = kinesis::body_handle;

enum class lookup_mode { linear, index, user_data };
enum class query_kind { ray, overlap };
enum class query_status { ok, hit_capacity, candidate_capacity, invalid_body };

struct hit {
  JPH::BodyID id;
  uint64_t key = 0;
  uint32_t subshape = 0;
  float fraction = 0;

  auto rank() const noexcept { return std::tuple(fraction, key, subshape); }
};

struct query_result {
  std::span<hit> storage;
  size_t count = 0;
  size_t candidates = 0;
  size_t offered = 0;
  query_status status = query_status::ok;

  std::span<const hit> hits() const noexcept { return storage.first(count); }
};

struct query {
  query_kind kind;
  JPH::RVec3 origin;
  JPH::Vec3 delta;
  const JPH::Shape* shape = nullptr;
};

template<class Base>
class bounded_collector final : public Base {
public:
  bounded_collector(query_result& result, size_t candidate_limit)
    : result_(result), candidate_limit_(candidate_limit) {}

  void OnBody(const JPH::Body&) override {
    ++result_.candidates;
    if (result_.candidates > candidate_limit_) stop(query_status::candidate_capacity);
  }

  void AddHit(const typename Base::ResultType& value) override {
    if (result_.status != query_status::ok) return;
    ++result_.offered;
    if (result_.count == result_.storage.size()) {
      stop(query_status::hit_capacity);
      return;
    }
    if constexpr (std::is_same_v<Base, JPH::CastRayCollector>) {
      const float fraction = value.mFraction == 0 ? 0.0f : value.mFraction;
      result_.storage[result_.count++] = {value.mBodyID, 0, value.mSubShapeID2.GetValue(), fraction};
    } else {
      result_.storage[result_.count++] = {value.mBodyID2, 0, value.mSubShapeID2.GetValue(), 0};
    }
  }

private:
  void stop(query_status status) {
    result_.status = status;
    this->ForceEarlyOut();
  }

  query_result& result_;
  size_t candidate_limit_;
};

struct limits {
  size_t bodies = 128;
  size_t commands = 128;
  size_t pairs = 2048;
  size_t events = 4096;
  size_t scratch = 8 * 1024 * 1024;
  uint32_t solver_pairs = 4096;
  uint32_t solver_contacts = 4096;
};

struct step_result {
  kinesis::step_error solver = kinesis::step_error::none;
  contact_status contacts = contact_status::ok;
  double update_us = 0;
  double gather_us = 0;
  double seal_us = 0;
  bool good() const noexcept {
    return solver == kinesis::step_error::none && contacts == contact_status::ok;
  }
};

inline double micros(std::chrono::steady_clock::duration duration) {
  return std::chrono::duration<double, std::micro>(duration).count();
}

class world {
public:
  world(const limits& cap, pair_storage pairs, event_storage events, uint32_t workers,
        bool shared, thread::atomic_pool& pool)
    : cap_(cap), events_(cap.pairs, cap.events, pairs, events),
      space_({"PHY02", world_layers, 2, world_collisions,
              {uint32_t(cap.bodies), 0, cap.solver_pairs, cap.solver_contacts}}),
      registry_(space_, {uint32_t(cap.bodies), uint32_t(cap.commands)}) {
    system_.SetContactListener(&events_);
    if (shared) {
      stepping_ = std::make_unique<kinesis::step_context>(cap.scratch, pool, workers);
    } else {
      // Штатный пул Jolt — только для сравнения с общим пулом движка.
      stock_ = std::make_unique<JPH::JobSystemThreadPool>();
      stock_->SetThreadInitFunction([](int i) { kinesis::set_job_lane(uint32_t(i + 1)); mark_jolt_thread(); });
      stock_->Init(JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers, int(workers));
      stepping_ = std::make_unique<kinesis::step_context>(cap.scratch, *stock_);
    }
  }

  using command_status = kinesis::body_status;
  using admission = kinesis::body_admission;

  admission queue(const JPH::Shape* shape, JPH::RVec3Arg position,
                  JPH::EMotionType motion, bool allow_sleep = true) {
    kinesis::body_desc desc;
    desc.shape = shape;
    desc.position = kinesis::jolt::to_glm(position);
    desc.layer = motion == JPH::EMotionType::Static ? fixed_layer : dynamic_layer;
    desc.kind = kinesis::motion(motion);
    desc.allow_sleep = allow_sleep;
    return registry_.queue(desc);
  }

  command_status publish() { return registry_.publish(); }
  command_status remove(body_handle handle) { return registry_.remove(handle); }

  bool published(body_handle handle) const { return registry_.published(handle); }

  bool active(body_handle handle) const {
    return published(handle) && system_.GetBodyInterface().IsActive(kinesis::jolt::to_jolt(registry_.id(handle)));
  }

  void impulse(body_handle handle, JPH::Vec3Arg amount) {
    if (!published(handle)) utils::error{}("PHY02 impulse: unpublished body key {}", handle.key);
    system_.GetBodyInterface().AddImpulse(kinesis::jolt::to_jolt(registry_.id(handle)), amount);
  }

  void optimize() { system_.OptimizeBroadPhase(); }

  step_result step() {
    if (poisoned_) utils::error{}("PHY02 step: world failed before publication");
    published_step_ = false;
    step_result result;
    const auto begin = std::chrono::steady_clock::now();
    {
      const backend_allocations scope;
      result.solver = space_.update(*stepping_, 1.0f / 60.0f, 1);
    }
    const auto updated = std::chrono::steady_clock::now();
    if (result.solver == kinesis::step_error::none) {
      result.contacts = events_.gather();
      const auto gathered = std::chrono::steady_clock::now();
      if (result.contacts == contact_status::ok) result.contacts = events_.seal();
      result.gather_us = micros(gathered - updated);
      result.seal_us = micros(std::chrono::steady_clock::now() - gathered);
    }
    result.update_us = micros(updated - begin);
    published_step_ = result.good();
    poisoned_ = !result.good();
    return result;
  }

  std::span<const contact_event> contacts() const noexcept {
    return published_step_ ? events_.output() : std::span<const contact_event>{};
  }

  // Explicit coarse query for callers that need candidate bodies. The normal
  // ray/overlap path uses Jolt's own traversal and doesn't repeat this query.
  query_result candidates(const JPH::AABox& bounds, std::span<hit> storage) const {
    class collector final : public JPH::CollideShapeBodyCollector {
    public:
      explicit collector(query_result& output) : output_(output) {}

      void AddHit(const JPH::BodyID& id) override {
        ++output_.candidates;
        if (output_.count == output_.storage.size()) {
          output_.status = query_status::candidate_capacity;
          ForceEarlyOut();
          return;
        }
        output_.storage[output_.count++] = {id};
      }

    private:
      query_result& output_;
    };

    if (poisoned_) utils::error{}("PHY02 coarse query: world failed before publication");
    query_result result{storage};
    collector collect(result);
    {
      const backend_allocations scope;
      system_.GetBroadPhaseQuery().CollideAABox(bounds, collect);
    }
    if (result.status != query_status::ok) {
      result.count = 0;
      return result;
    }
    for (auto& item : storage.first(result.count)) {
      item.key = resolve(item.id, lookup_mode::index);
      if (!item.key) {
        result.count = 0;
        result.status = query_status::invalid_body;
        return result;
      }
    }
    const auto data = storage.first(result.count);
    utils::deterministic_sort(data.begin(), data.end(),
      [](const hit& a, const hit& b) { return a.key < b.key; });
    return result;
  }

  query_result run(const query& cmd, std::span<hit> storage, size_t candidates, lookup_mode lookup) const {
    query_result result{storage};
    if (poisoned_) utils::error{}("PHY02 query: world failed before publication");
    {
      const backend_allocations scope;
      const auto& narrow = system_.GetNarrowPhaseQuery();
      if (cmd.kind == query_kind::ray) {
        bounded_collector<JPH::CastRayCollector> collector(result, candidates);
        narrow.CastRay(JPH::RRayCast(cmd.origin, cmd.delta), {}, collector);
      } else {
        bounded_collector<JPH::CollideShapeCollector> collector(result, candidates);
        narrow.CollideShape(cmd.shape, JPH::Vec3::sOne(), JPH::RMat44::sTranslation(cmd.origin), {},
                            cmd.origin, collector);
      }
    }
    for (size_t i = 0; i < result.count && result.status == query_status::ok; ++i) {
      auto& item = storage[i];
      item.key = resolve(item.id, lookup);
      if (!item.key) result.status = query_status::invalid_body;
    }
    if (result.status != query_status::ok) result.count = 0;
    const auto data = storage.first(result.count);
    utils::deterministic_sort(data.begin(), data.end(),
      [](const hit& a, const hit& b) { return a.rank() < b.rank(); });
    // Narrow phase can produce several contact points for one exact shape pair.
    result.count = size_t(std::unique(data.begin(), data.end(),
      [](const hit& a, const hit& b) { return a.rank() == b.rank(); }) - data.begin());
    return result;
  }

  static size_t objects(std::span<const hit> hits, std::span<uint64_t> out) {
    // Callers provide at least as many slots as hits. Build a list sorted by stable
    // key for a linear enter/exit diff, independently of ray distance ordering.
    for (size_t i = 0; i < hits.size(); ++i) out[i] = hits[i].key;
    const auto working = out.first(hits.size());
    utils::deterministic_sort(working.begin(), working.end(), std::less{});
    return size_t(std::unique(working.begin(), working.end()) - working.begin());
  }

  void append_state(std::vector<uint64_t>& trace) const {
    const auto& bodies = system_.GetBodyInterface();
    for (uint32_t i = 0; i < registry_.capacity(); ++i) {
      const auto handle = registry_.at(i);
      if (!handle) continue;
      const auto id = kinesis::jolt::to_jolt(registry_.id(handle));
      trace.push_back(handle.key);
      const auto p = bodies.GetPosition(id);
      trace.push_back(std::bit_cast<uint64_t>(double(p.GetX())));
      trace.push_back(std::bit_cast<uint64_t>(double(p.GetY())));
      trace.push_back(std::bit_cast<uint64_t>(double(p.GetZ())));
      const auto q = bodies.GetRotation(id);
      const auto v = bodies.GetLinearVelocity(id);
      const auto w = bodies.GetAngularVelocity(id);
      for (auto x : {q.GetX(), q.GetY(), q.GetZ(), q.GetW(), v.GetX(), v.GetY(), v.GetZ(),
                     w.GetX(), w.GetY(), w.GetZ()}) trace.push_back(std::bit_cast<uint32_t>(x));
      trace.push_back(bodies.IsActive(id));
    }
  }

  size_t body_peak() const noexcept { return registry_.body_peak(); }
  const limits& capacity() const noexcept { return cap_; }
  size_t command_peak() const noexcept { return registry_.command_peak(); }
  size_t scratch_peak() const noexcept { return stepping_->scratch_peak(); }
  bool scratch_empty() const noexcept { return stepping_->scratch_empty(); }
  size_t event_peak() const noexcept { return events_.event_peak(); }
  size_t pair_peak() const noexcept { return events_.pair_peak(); }
  size_t pair_bytes() const noexcept { return events_.pair_bytes(); }
  size_t queue_peak() const noexcept { return stepping_->queue_peak(); }
  size_t reserved_bytes() const noexcept {
    return registry_.reserved_bytes() + events_.reserved_bytes()
      + stepping_->queue_capacity() * sizeof(void*);
  }

private:
  uint64_t resolve(JPH::BodyID id, lookup_mode lookup) const {
    switch (lookup) {
      case lookup_mode::linear:
        for (uint32_t i = 0; i < registry_.capacity(); ++i) {
          const auto handle = registry_.at(i);
          if (handle && kinesis::jolt::to_jolt(registry_.id(handle)) == id) return handle.key;
        }
        return 0;
      case lookup_mode::index:
        return registry_.resolve(kinesis::jolt::to_kinesis(id)).key;
      case lookup_mode::user_data: {
        // Реестр пишет ключ ручки в пользовательские данные тела.
        const body_handle handle{system_.GetBodyInterface().GetUserData(id), registry_.owner()};
        return kinesis::jolt::to_jolt(registry_.id(handle)) == id ? handle.key : 0;
      }
    }
    return 0;
  }

  limits cap_;
  contact_log events_;
  kinesis::world space_;
  JPH::PhysicsSystem& system_ = space_.system();
  // Реестр умирает раньше мира: его деструктор убирает опубликованные тела.
  kinesis::body_registry registry_;
  std::unique_ptr<JPH::JobSystemThreadPool> stock_;
  std::unique_ptr<kinesis::step_context> stepping_;
  bool published_step_ = false;
  bool poisoned_ = false;
};

} // namespace devils_engine::phy02
