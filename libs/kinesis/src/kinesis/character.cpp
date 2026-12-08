#include "devils_engine/kinesis/character.h"

#include <cmath>

#include <Jolt/Jolt.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>

#include "devils_engine/kinesis/jolt/convert.h"
#include "devils_engine/kinesis/world.h"
#include "devils_engine/utils/error.h"

namespace devils_engine::kinesis {

shape_ref capsule_at_feet(const float radius, const float half_cylinder, const float centre) {
  if (!(radius > 0) || !(half_cylinder > 0) || !std::isfinite(radius + half_cylinder) || !std::isfinite(centre))
    utils::error{}("kinesis capsule at feet: radius {} and half cylinder {} must be positive, centre {} finite",
                   radius, half_cylinder, centre);
  const JPH::RotatedTranslatedShapeSettings settings(JPH::Vec3(0, centre, 0), JPH::Quat::sIdentity(),
                                                     new JPH::CapsuleShapeSettings(half_cylinder, radius));
  const auto shape = settings.Create();
  if (shape.HasError())
    utils::error{}("kinesis capsule at feet (radius {}, half cylinder {}, centre {}): {}", radius, half_cylinder,
                   centre, shape.GetError().c_str());
  return shape.Get().GetPtr();
}

namespace {

// Все запросы персонажа идут с одним набором фильтров: слой мира или все слои, плюс фильтр тел.
template <typename F>
decltype(auto) with_filters(const JPH::PhysicsSystem& system, const std::optional<object_layer> layer,
                            const JPH::BodyFilter* body_filter, F&& call) {
  static const JPH::BodyFilter any_body;
  const auto& bodies = body_filter != nullptr ? *body_filter : any_body;
  if (layer) {
    const auto broad = system.GetDefaultBroadPhaseLayerFilter(*layer);
    const auto objects = system.GetDefaultLayerFilter(*layer);
    return call(broad, objects, bodies);
  }
  const JPH::BroadPhaseLayerFilter any_broad;
  const JPH::ObjectLayerFilter any_object;
  return call(any_broad, any_object, bodies);
}

}

character::character(world& space, const character_desc& desc, const glm::vec3& feet, const glm::quat& rotation,
                     step_context& context)
    : world_(&space), body_filter_(desc.body_filter), layer_(desc.layer), name_(desc.name) {
  if (name_.empty()) utils::error{}("kinesis world '{}': a character needs a name", space.name());
  if (!desc.shape) utils::error{}("kinesis world '{}': character '{}' has no shape", space.name(), name_);
  if (!(desc.support_height > 0) || !(desc.padding > 0) || !(desc.mass > 0) || !(desc.max_strength >= 0))
    utils::error{}("kinesis world '{}': character '{}' support height {}, padding {}, mass {}, strength {} are out of range",
                   space.name(), name_, desc.support_height, desc.padding, desc.mass, desc.max_strength);

  JPH::CharacterVirtualSettings settings;
  settings.mShape = desc.shape.get();
  settings.mCharacterPadding = desc.padding;
  settings.mSupportingVolume = JPH::Plane(JPH::Vec3::sAxisY(), -desc.support_height);
  settings.mMass = desc.mass;
  settings.mMaxStrength = desc.max_strength;
  if (desc.inner_shape) {
    settings.mInnerBodyShape = desc.inner_shape.get();
    settings.mInnerBodyLayer = desc.inner_layer;
  }
  controller_ = new JPH::CharacterVirtual(&settings, jolt::to_jolt(feet), jolt::to_jolt(rotation), desc.user_data,
                                          &space.system());
  if (desc.inner_shape && controller_->GetInnerBodyID().IsInvalid())
    utils::error{}("kinesis world '{}': character '{}' found no body slot for its inner body ({} of {} in use)",
                   space.name(), name_, space.system().GetNumBodies(), space.system().GetMaxBodies());
  space.attach(controller_.get());
  refresh(context);
}

character::~character() {
  if (controller_) world_->detach(controller_.get());
}

character::character(character&& other) noexcept
    : controller_(std::move(other.controller_)), world_(other.world_), body_filter_(other.body_filter_),
      layer_(other.layer_), name_(std::move(other.name_)) {}

character& character::operator=(character&& other) noexcept {
  if (this == &other) return *this;
  // Новый персонаж уже создан (other), прежний освобождается после — как у Ref = new.
  if (controller_) world_->detach(controller_.get());
  controller_ = std::move(other.controller_);
  world_ = other.world_;
  body_filter_ = other.body_filter_;
  layer_ = other.layer_;
  name_ = std::move(other.name_);
  return *this;
}

bool character::grounded() const noexcept {
  return controller_->GetGroundState() == JPH::CharacterBase::EGroundState::OnGround;
}

void character::refresh(step_context& context) {
  with_filters(world_->system(), layer_, body_filter_, [&](const auto& broad, const auto& objects, const auto& bodies) {
    controller_->RefreshContacts(broad, objects, bodies, {}, context.allocator());
  });
}

void character::update(step_context& context, const float seconds, const glm::vec3& gravity, const float step_up,
                       const float stick_down) {
  JPH::CharacterVirtual::ExtendedUpdateSettings settings;
  settings.mWalkStairsStepUp = step_up != 0 ? JPH::Vec3(0, step_up, 0) : JPH::Vec3::sZero();
  settings.mStickToFloorStepDown = stick_down != 0 ? JPH::Vec3(0, -stick_down, 0) : JPH::Vec3::sZero();
  with_filters(world_->system(), layer_, body_filter_, [&](const auto& broad, const auto& objects, const auto& bodies) {
    controller_->ExtendedUpdate(seconds, jolt::to_jolt(gravity), settings, broad, objects, bodies, {}, context.allocator());
  });
}

bool character::stick_to_floor(step_context& context, const float distance) {
  return with_filters(world_->system(), layer_, body_filter_, [&](const auto& broad, const auto& objects, const auto& bodies) {
    return controller_->StickToFloor(JPH::Vec3(0, -distance, 0), broad, objects, bodies, {}, context.allocator());
  });
}

bool character::set_shape(step_context& context, const JPH::Shape* shape, const float max_penetration) {
  return with_filters(world_->system(), layer_, body_filter_, [&](const auto& broad, const auto& objects, const auto& bodies) {
    return controller_->SetShape(shape, max_penetration, broad, objects, bodies, {}, context.allocator());
  });
}

}
