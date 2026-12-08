#include "devils_engine/kinesis/world.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <type_traits>

#include <Jolt/Jolt.h>
#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayerInterfaceTable.h>
#include <Jolt/Physics/Collision/BroadPhase/ObjectVsBroadPhaseLayerFilterTable.h>
#include <Jolt/Physics/Collision/ObjectLayerPairFilterTable.h>
#include <Jolt/Physics/PhysicsSystem.h>

#include "devils_engine/kinesis/jolt/shared_jobs.h"
#include "devils_engine/thread/atomic_pool.h"
#include "devils_engine/utils/error.h"

namespace devils_engine::kinesis {

// Ограниченный scratch шага: Jolt берёт из него стеком внутри Update. Отказ приходит из
// глубины решателя, где исключение пройти не может, поэтому остановка — abort с сообщением.
class step_context::scratch final : public JPH::TempAllocator {
public:
  explicit scratch(const size_t capacity) : arena_(JPH::uint(capacity)) {}

  void* Allocate(const JPH::uint size) override {
    if (!arena_.CanAllocate(size)) {
      std::fprintf(stderr, "kinesis solver scratch: used %zu + request %u bytes exceeds limit %zu\n",
                   size_t(arena_.GetUsage()), size, size_t(arena_.GetSize()));
      std::fflush(stderr);
      std::abort();
    }
    void* result = arena_.Allocate(size);
    peak_ = std::max(peak_, size_t(arena_.GetUsage()));
    return result;
  }

  void Free(void* address, const JPH::uint size) override { arena_.Free(address, size); }

  size_t peak() const noexcept { return peak_; }
  size_t capacity() const noexcept { return arena_.GetSize(); }
  bool empty() const noexcept { return arena_.IsEmpty(); }

private:
  JPH::TempAllocatorImpl arena_;
  size_t peak_ = 0;
};

static_assert(std::is_same_v<object_layer, JPH::ObjectLayer>, "kinesis::object_layer must match OBJECT_LAYER_BITS");
static_assert(uint32_t(step_error::manifold_cache_full) == uint32_t(JPH::EPhysicsUpdateError::ManifoldCacheFull));
static_assert(uint32_t(step_error::body_pair_cache_full) == uint32_t(JPH::EPhysicsUpdateError::BodyPairCacheFull));
static_assert(uint32_t(step_error::contact_constraints_full) ==
              uint32_t(JPH::EPhysicsUpdateError::ContactConstraintsFull));

// Таблицы слоёв и сам PhysicsSystem. Фильтр против broadphase снимает копию обеих таблиц при
// создании, поэтому таблицы — отдельные объекты, заполняемые до него.
struct world::state {
  std::unique_ptr<JPH::BroadPhaseLayerInterfaceTable> broad;
  std::unique_ptr<JPH::ObjectLayerPairFilterTable> pairs;
  std::unique_ptr<JPH::ObjectVsBroadPhaseLayerFilterTable> broad_filter;
  JPH::PhysicsSystem system;
};

namespace {

void check_scratch(const size_t bytes) {
  if (bytes == 0) utils::error{}("kinesis step context: zero scratch bytes");
  if (bytes > UINT32_MAX) utils::error{}("kinesis step context: scratch of {} bytes exceeds Jolt's 32-bit limit", bytes);
}

}

step_context::step_context(const size_t scratch_bytes) {
  check_scratch(scratch_bytes);
  scratch_ = std::make_unique<scratch>(scratch_bytes);
  owned_jobs_ = std::make_unique<JPH::JobSystemSingleThreaded>(JPH::cMaxPhysicsJobs);
  jobs_ = owned_jobs_.get();
}

step_context::step_context(const size_t scratch_bytes, thread::atomic_pool& pool, const uint32_t workers) {
  check_scratch(scratch_bytes);
  scratch_ = std::make_unique<scratch>(scratch_bytes);
  auto shared = std::make_unique<shared_jobs>(pool, workers, JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers);
  shared_ = shared.get();
  owned_jobs_ = std::move(shared);
  jobs_ = owned_jobs_.get();
}

step_context::step_context(const size_t scratch_bytes, JPH::JobSystem& external) {
  check_scratch(scratch_bytes);
  scratch_ = std::make_unique<scratch>(scratch_bytes);
  jobs_ = &external;
}

step_context::~step_context() = default;

JPH::TempAllocator& step_context::allocator() noexcept { return *scratch_; }
size_t step_context::scratch_capacity() const noexcept { return scratch_->capacity(); }
size_t step_context::scratch_peak() const noexcept { return scratch_->peak(); }
bool step_context::scratch_empty() const noexcept { return scratch_->empty(); }
size_t step_context::queue_peak() const noexcept { return shared_ ? shared_->peak() : 0; }
size_t step_context::queue_capacity() const noexcept { return shared_ ? shared_->capacity() : 0; }

world::world(const world_desc& desc) : name_(desc.name), frame_(desc.frame), state_(std::make_unique<state>()) {
  if (name_.empty()) utils::error{}("kinesis world: empty name");
  if (desc.layers.empty()) utils::error{}("kinesis world '{}': no object layers", name_);
  if (desc.layers.size() >= JPH::cObjectLayerInvalid)
    utils::error{}("kinesis world '{}': {} object layers exceed the limit {}", name_, desc.layers.size(),
                   uint32_t(JPH::cObjectLayerInvalid) - 1);
  if (desc.broad_phase_layers == 0 || desc.broad_phase_layers > 255)
    utils::error{}("kinesis world '{}': {} broad phase layers, expected 1..255", name_, desc.broad_phase_layers);
  if (desc.limits.bodies == 0 || desc.limits.body_pairs == 0 || desc.limits.contact_constraints == 0)
    utils::error{}("kinesis world '{}': limits bodies {}, body pairs {}, contact constraints {} must be positive",
                   name_, desc.limits.bodies, desc.limits.body_pairs, desc.limits.contact_constraints);
  if (frame_ && !(frame_->span > 0))
    utils::error{}("kinesis world '{}': chunk span {} m must be positive", name_, frame_->span);

  const auto count = JPH::uint(desc.layers.size());
  auto& broad_ = state_->broad;
  auto& pairs_ = state_->pairs;
  auto& broad_filter_ = state_->broad_filter;
  broad_ = std::make_unique<JPH::BroadPhaseLayerInterfaceTable>(count, desc.broad_phase_layers);
  pairs_ = std::make_unique<JPH::ObjectLayerPairFilterTable>(count);
  for (size_t i = 0; i < desc.layers.size(); ++i) {
    const auto& item = desc.layers[i];
    if (item.name.empty()) utils::error{}("kinesis world '{}': object layer {} has no name", name_, i);
    for (size_t j = 0; j < i; ++j) {
      if (desc.layers[j].name == item.name)
        utils::error{}("kinesis world '{}': object layer name '{}' repeats at {} and {}", name_, item.name, j, i);
    }
    if (item.broad_phase >= desc.broad_phase_layers)
      utils::error{}("kinesis world '{}': object layer '{}' maps to broad phase layer {}, world has {}", name_,
                     item.name, item.broad_phase, desc.broad_phase_layers);
    broad_->MapObjectToBroadPhaseLayer(JPH::ObjectLayer(i), JPH::BroadPhaseLayer(item.broad_phase));
  }
  for (const auto& pair : desc.collisions) {
    if (pair.first >= count || pair.second >= count)
      utils::error{}("kinesis world '{}': collision pair ({}, {}) outside {} object layers", name_, pair.first,
                     pair.second, count);
    pairs_->EnableCollision(pair.first, pair.second);
  }
  // Фильтр снимает копию обеих таблиц при создании: строить только после заполнения.
  broad_filter_ = std::make_unique<JPH::ObjectVsBroadPhaseLayerFilterTable>(*broad_, desc.broad_phase_layers, *pairs_, count);
  state_->system.Init(desc.limits.bodies, desc.limits.body_mutexes, desc.limits.body_pairs, desc.limits.contact_constraints,
               *broad_, *broad_filter_, *pairs_);
}

world::~world() {
  if (!characters_.empty()) {
    std::fprintf(stderr, "kinesis world '%s': destroyed while %zu characters still live in it\n", name_.c_str(),
                 characters_.size());
    std::fflush(stderr);
    std::abort();
  }
  if (registries_ != 0) {
    std::fprintf(stderr, "kinesis world '%s': destroyed while %u body registries still use it\n", name_.c_str(),
                 registries_);
    std::fflush(stderr);
    std::abort();
  }
  JPH::BodyIDVector remaining;
  state_->system.GetBodies(remaining);
  auto& interface = state_->system.GetBodyInterface();
  for (const auto id : remaining) {
    if (interface.IsAdded(id)) interface.RemoveBody(id);
    interface.DestroyBody(id);
  }
}

JPH::PhysicsSystem& world::system() noexcept { return state_->system; }
const JPH::PhysicsSystem& world::system() const noexcept { return state_->system; }
JPH::BodyInterface& world::bodies() noexcept { return state_->system.GetBodyInterface(); }
const JPH::BodyInterface& world::bodies() const noexcept { return state_->system.GetBodyInterface(); }

step_error world::update(step_context& context, const float seconds, const int collision_steps) {
  ++steps_;
  if (context.shared_) context.shared_->start();
  const auto result = state_->system.Update(seconds, collision_steps, context.scratch_.get(), context.jobs_);
  if (context.shared_) context.shared_->finish();
  return step_error(uint32_t(result));
}

void world::step(step_context& context, const float seconds, const int collision_steps) {
  const auto result = update(context, seconds, collision_steps);
  if (result != step_error::none)
    utils::error{}("kinesis world '{}' step {}: Jolt update flags {:#x}", name_, steps_, uint32_t(result));
}

const chunk_frame& world::frame() const {
  if (!frame_) utils::error{}("kinesis world '{}': has no chunk frame", name_);
  return *frame_;
}

glm::vec3 world::local(const utils::chunk_address& address) const {
  const auto& reference = frame();
  return utils::chunk_offset(address.key, reference.origin, reference.span) + glm::vec3(address.position);
}

utils::chunk_address world::address(const glm::vec3& position) const {
  const auto& reference = frame();
  utils::chunk_address result{reference.origin, glm::dvec3(position)};
  utils::rebase(result, reference.span);
  return result;
}

glm::vec3 world::shift_origin(const utils::chunk_key& origin) {
  const auto& reference = frame();
  const auto shift = utils::chunk_offset(origin, reference.origin, reference.span);
  frame_->origin = origin;
  if (shift == glm::vec3(0)) return shift;
  const JPH::Vec3 move(shift.x, shift.y, shift.z);
  JPH::BodyIDVector ids;
  state_->system.GetBodies(ids);
  auto& bodies = state_->system.GetBodyInterface();
  for (const auto id : ids) bodies.SetPosition(id, bodies.GetPosition(id) - move, JPH::EActivation::DontActivate);
  // Внутреннее тело персонажа уже сдвинуто как тело; SetPosition ставит его по персонажу заново.
  for (auto* character : characters_) character->SetPosition(character->GetPosition() - move);
  return shift;
}

void world::attach(JPH::CharacterVirtual* character) { characters_.push_back(character); }

void world::detach(JPH::CharacterVirtual* character) noexcept {
  const auto found = std::find(characters_.begin(), characters_.end(), character);
  if (found != characters_.end()) characters_.erase(found);
}

}
