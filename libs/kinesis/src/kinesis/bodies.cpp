#include "devils_engine/kinesis/bodies.h"

#include <algorithm>
#include <atomic>
#include <utility>
#include <vector>

#include <Jolt/Jolt.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>

#include "devils_engine/kinesis/jolt/convert.h"
#include "devils_engine/kinesis/world.h"
#include "devils_engine/utils/error.h"

namespace devils_engine::kinesis {

static_assert(uint8_t(motion::fixed) == uint8_t(JPH::EMotionType::Static));
static_assert(uint8_t(motion::kinematic) == uint8_t(JPH::EMotionType::Kinematic));
static_assert(uint8_t(motion::dynamic) == uint8_t(JPH::EMotionType::Dynamic));
static_assert(uint8_t(motion_quality::discrete) == uint8_t(JPH::EMotionQuality::Discrete));
static_assert(uint8_t(motion_quality::linear_cast) == uint8_t(JPH::EMotionQuality::LinearCast));
static_assert(body_id{}.value == JPH::BodyID::cInvalidBodyID);

namespace {

std::atomic<uint64_t> next_owner{1};

uint64_t key_of(const uint32_t generation, const uint32_t index) noexcept {
  return (uint64_t(generation) << 32) | (index + 1);
}

}

struct body_registry::state {
  enum class place { free, queued, published, retired };
  struct slot {
    JPH::BodyID id;
    uint32_t generation = 1;
    place state = place::free;
  };
  struct reverse_entry {
    JPH::BodyID id;
    uint64_t key = 0;
  };
  struct command {
    body_desc desc;
    uint64_t key;
    uint32_t index;
  };

  explicit state(const registry_limits& limits, const uint32_t world_bodies)
      : commands(limits.commands), slots(limits.bodies), reverse(world_bodies) {
    free.reserve(limits.bodies);
    pending.reserve(limits.commands);
    batch.reserve(limits.commands);
    for (auto i = limits.bodies; i > 0; --i) free.push_back(i - 1);
  }

  const slot* find(const body_handle handle) const noexcept {
    const auto index = uint32_t(handle.key);
    if (handle.owner != owner || index == 0 || index > slots.size()) return nullptr;
    const auto& item = slots[index - 1];
    return item.generation == uint32_t(handle.key >> 32) && (item.state == place::queued || item.state == place::published)
             ? &item
             : nullptr;
  }
  slot* find(const body_handle handle) noexcept { return const_cast<slot*>(std::as_const(*this).find(handle)); }

  size_t commands;
  std::vector<slot> slots;
  std::vector<reverse_entry> reverse;
  std::vector<uint32_t> free;
  std::vector<command> pending;
  std::vector<JPH::BodyID> batch;
  size_t live = 0;
  size_t body_peak = 0;
  size_t command_peak = 0;
  const uint64_t owner = next_owner.fetch_add(1, std::memory_order_relaxed);
};

body_registry::body_registry(world& space, const registry_limits& limits) : world_(space) {
  if (limits.bodies == 0 || limits.commands == 0)
    utils::error{}("kinesis world '{}': body registry limits {} bodies, {} commands must be positive", space.name(),
                   limits.bodies, limits.commands);
  if (limits.bodies == UINT32_MAX)
    utils::error{}("kinesis world '{}': body registry of {} places leaves no key for the last place", space.name(),
                   limits.bodies);
  state_ = std::make_unique<state>(limits, space.system().GetMaxBodies());
  ++space.registries_;
}

body_registry::~body_registry() {
  auto& bodies = world_.bodies();
  for (const auto& item : state_->slots) {
    if (item.state == state::place::published) {
      bodies.RemoveBody(item.id);
      bodies.DestroyBody(item.id);
    }
  }
  --world_.registries_;
}

body_admission body_registry::queue(const body_desc& desc) {
  auto& s = *state_;
  if (!desc.shape) utils::error{}("kinesis world '{}': body registry got a body without a shape", world_.name());
  if (desc.mass < 0)
    utils::error{}("kinesis world '{}': body registry got a body of negative mass {} kg", world_.name(), desc.mass);
  if (s.pending.size() == s.commands) return {body_status::command_capacity, {}};
  if (s.free.empty()) return {body_status::body_capacity, {}};
  const uint32_t index = s.free.back();
  s.free.pop_back();
  auto& item = s.slots[index];
  item.state = state::place::queued;
  const auto key = key_of(item.generation, index);
  s.pending.push_back({desc, key, index});
  s.command_peak = std::max(s.command_peak, s.pending.size());
  return {body_status::ok, {key, s.owner}};
}

body_status body_registry::publish() {
  auto& s = *state_;
  if (s.pending.empty()) return body_status::ok;
  s.batch.clear();
  auto& bodies = world_.bodies();
  for (const auto& item : s.pending) {
    const auto& desc = item.desc;
    JPH::BodyCreationSettings settings(desc.shape.get(), jolt::to_jolt(desc.position), jolt::to_jolt(desc.rotation),
                                       jolt::to_jolt(desc.kind), desc.layer);
    settings.mUserData = item.key;
    settings.mAllowSleeping = desc.allow_sleep;
    settings.mFriction = desc.friction;
    settings.mMotionQuality = JPH::EMotionQuality(desc.quality);
    if (desc.mass > 0) {
      settings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
      settings.mMassPropertiesOverride.mMass = desc.mass;
    }
    auto* body = bodies.CreateBody(settings);
    if (body == nullptr) {
      for (const auto id : s.batch) bodies.DestroyBody(id);
      for (const auto& queued : s.pending) s.slots[queued.index].id = {};
      s.batch.clear();
      return body_status::body_capacity;
    }
    s.slots[item.index].id = body->GetID();
    s.batch.push_back(body->GetID());
  }
  const auto prepared = bodies.AddBodiesPrepare(s.batch.data(), int(s.batch.size()));
  bodies.AddBodiesFinalize(s.batch.data(), int(s.batch.size()), prepared, JPH::EActivation::Activate);
  // Prepare может переставить пакет, но место получило номер прямо из CreateBody.
  for (const auto& item : s.pending) {
    auto& place = s.slots[item.index];
    place.state = state::place::published;
    s.reverse[place.id.GetIndex()] = {place.id, item.key};
  }
  s.live += s.pending.size();
  s.body_peak = std::max(s.body_peak, s.live);
  s.pending.clear();
  s.batch.clear();
  return body_status::ok;
}

body_status body_registry::remove(const body_handle handle) {
  auto& s = *state_;
  auto* item = s.find(handle);
  if (item == nullptr) return body_status::stale;
  const auto index = uint32_t(handle.key) - 1;
  if (item->state == state::place::queued) {
    const auto found =
        std::find_if(s.pending.begin(), s.pending.end(), [index](const auto& command) { return command.index == index; });
    if (found == s.pending.end())
      utils::error{}("kinesis world '{}': body registry lost the queued command of place {}", world_.name(), index);
    s.pending.erase(found);
  } else {
    auto& bodies = world_.bodies();
    bodies.RemoveBody(item->id);
    bodies.DestroyBody(item->id);
    s.reverse[item->id.GetIndex()] = {};
    --s.live;
  }
  item->id = {};
  if (item->generation != UINT32_MAX) {
    item->state = state::place::free;
    ++item->generation;
    s.free.push_back(index);
  } else {
    item->state = state::place::retired;
  }
  return body_status::ok;
}

bool body_registry::queued(const body_handle handle) const noexcept {
  const auto* item = state_->find(handle);
  return item != nullptr && item->state == state::place::queued;
}

bool body_registry::published(const body_handle handle) const noexcept {
  const auto* item = state_->find(handle);
  return item != nullptr && item->state == state::place::published;
}

body_id body_registry::id(const body_handle handle) const noexcept {
  const auto* item = state_->find(handle);
  return item != nullptr && item->state == state::place::published ? jolt::to_kinesis(item->id) : body_id{};
}

body_handle body_registry::resolve(const body_id id) const noexcept {
  const auto& s = *state_;
  const auto jolt_id = jolt::to_jolt(id);
  if (jolt_id.IsInvalid() || jolt_id.GetIndex() >= s.reverse.size()) return {};
  const auto& entry = s.reverse[jolt_id.GetIndex()];
  return entry.id == jolt_id ? body_handle{entry.key, s.owner} : body_handle{};
}

body_handle body_registry::at(const uint32_t slot) const noexcept {
  const auto& s = *state_;
  if (slot >= s.slots.size()) return {};
  const auto& item = s.slots[slot];
  return item.state == state::place::published ? body_handle{key_of(item.generation, slot), s.owner} : body_handle{};
}

uint64_t body_registry::owner() const noexcept { return state_->owner; }
uint32_t body_registry::capacity() const noexcept { return uint32_t(state_->slots.size()); }
size_t body_registry::live() const noexcept { return state_->live; }
size_t body_registry::body_peak() const noexcept { return state_->body_peak; }
size_t body_registry::command_peak() const noexcept { return state_->command_peak; }

size_t body_registry::reserved_bytes() const noexcept {
  const auto& s = *state_;
  return s.slots.capacity() * sizeof(state::slot) + s.reverse.capacity() * sizeof(state::reverse_entry) +
         s.free.capacity() * sizeof(uint32_t) + s.pending.capacity() * sizeof(state::command) +
         s.batch.capacity() * sizeof(JPH::BodyID);
}

}
