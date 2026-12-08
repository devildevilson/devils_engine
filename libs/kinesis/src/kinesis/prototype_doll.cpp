#include "devils_engine/kinesis/prototype_doll.h"

#include <Jolt/Jolt.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Constraints/HingeConstraint.h>
#include <Jolt/Physics/Constraints/SwingTwistConstraint.h>
#include <Jolt/Physics/Ragdoll/Ragdoll.h>

#include "devils_engine/kinesis/jolt/convert.h"
#include "devils_engine/utils/error.h"

namespace devils_engine::kinesis::prototype_doll {
namespace {

using JPH::Vec3;
using jolt::to_glm;
using jolt::to_jolt;

const std::array<joint, part_count> joint_table{{
  {"pelvis", -1, {0, 0, 0}, {0, 0, 0}, 0, 0, 0},
  {"chest", 0, {0, .12f, 0}, {0, -.20f, 0}, 0, 30, 24},
  {"head", 1, {0, .22f, 0}, {0, -.18f, 0}, 0, 43, 45},
  {"left arm", 1, {0, .14f, -.235f}, {0, .14f, 0}, 0, 75, 50},
  {"left forearm", 3, {0, -.15f, 0}, {0, .125f, 0}, 1, 135, 0},
  {"right arm", 1, {0, .14f, .235f}, {0, .14f, 0}, 0, 75, 50},
  {"right forearm", 5, {0, -.15f, 0}, {0, .125f, 0}, 1, 135, 0},
  {"left thigh", 0, {0, -.10f, -.115f}, {0, .195f, 0}, 0, 66, 38},
  {"left shin", 7, {0, -.205f, 0}, {0, .18f, 0}, -1, 115, 0},
  {"right thigh", 0, {0, -.10f, .115f}, {0, .195f, 0}, 0, 66, 38},
  {"right shin", 9, {0, -.205f, 0}, {0, .18f, 0}, -1, 115, 0},
}};

const std::array<part_shape, part_count> shape_table{{
  {form::box, {.123f, .115f, .192f}, 12},
  {form::box, {.135f, .205f, .172f}, 19},
  {form::sphere, {.145f, 0, .145f}, 5},
  {form::capsule, {.070f, .080f, .070f}, 3},
  {form::capsule, {.059f, .085f, .059f}, 2},
  {form::capsule, {.070f, .080f, .070f}, 3},
  {form::capsule, {.059f, .085f, .059f}, 2},
  {form::capsule, {.089f, .110f, .089f}, 8},
  {form::capsule, {.075f, .108f, .075f}, 4},
  {form::capsule, {.089f, .110f, .089f}, 8},
  {form::capsule, {.075f, .108f, .075f}, 4},
}};

JPH::RefConst<JPH::Shape> make_shape(const part_shape& shape) {
  switch (shape.kind) {
    case form::box: return new JPH::BoxShape(to_jolt(shape.size), .025f);
    case form::sphere: return new JPH::SphereShape(shape.size.x);
    case form::capsule: return new JPH::CapsuleShape(shape.size.y, shape.size.x);
  }
  utils::error{}("kinesis prototype doll: unknown part form {}", int(shape.kind));
}

}

const std::array<part_shape, part_count>& shapes() { return shape_table; }
const std::array<joint, part_count>& joints() { return joint_table; }

namespace {

// Поза в типах Jolt: та же арифметика, что и прежде, переводы на границе копируют значения.
struct jolt_pose {
  JPH::RVec3 position;
  JPH::Quat rotation;
};

std::array<jolt_pose, part_count> pose_in_jolt(const JPH::RVec3Arg feet, const float yaw, const float pelvis_height,
                                               const std::array<float, part_count>& bend) {
  std::array<jolt_pose, part_count> result;
  result[0] = {feet + Vec3(0, pelvis_height, 0), JPH::Quat::sRotation(Vec3::sAxisY(), yaw)};
  for (size_t i = 1; i < result.size(); ++i) {
    const auto& link = joint_table[i];
    const auto& parent = result[size_t(link.parent)];
    auto& child = result[i];
    child.rotation = parent.rotation * JPH::Quat::sRotation(Vec3::sAxisZ(), bend[i]);
    child.position = parent.position + parent.rotation * to_jolt(link.anchor_parent) -
                     child.rotation * to_jolt(link.anchor_child);
  }
  return result;
}

}

std::array<part_pose, part_count> pose(const glm::vec3& feet, const float yaw, const float pelvis_height,
                                       const std::array<float, part_count>& bend) {
  const auto parts = pose_in_jolt(to_jolt(feet), yaw, pelvis_height, bend);
  std::array<part_pose, part_count> result;
  for (size_t i = 0; i < parts.size(); ++i) result[i] = {to_glm(parts[i].position), to_glm(parts[i].rotation)};
  return result;
}

std::array<part_pose, part_count> standing_pose(const glm::vec3& feet, const float yaw) {
  return pose(feet, yaw, standing_pelvis_height, {});
}

ref<JPH::RagdollSettings> recipe(const object_layer layer) {
  JPH::Ref<JPH::RagdollSettings> settings = new JPH::RagdollSettings;
  settings->mSkeleton = new JPH::Skeleton;
  const auto rest = pose_in_jolt(JPH::RVec3::sZero(), 0, standing_pelvis_height, {});
  std::array<JPH::Mat44, part_count> rest_matrices;
  for (size_t i = 0; i < joint_table.size(); ++i) {
    const auto& link = joint_table[i];
    settings->mSkeleton->AddJoint(link.name, link.parent);
    auto& body = settings->mParts.emplace_back();
    body.SetShape(make_shape(shape_table[i]));
    body.mPosition = rest[i].position;
    body.mRotation = rest[i].rotation;
    body.mObjectLayer = layer;
    body.mMotionType = JPH::EMotionType::Dynamic;
    body.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
    body.mMassPropertiesOverride.mMass = shape_table[i].mass;
    body.mFriction = .65f;
    body.mLinearDamping = .17f;
    body.mAngularDamping = .27f;
    rest_matrices[i] = JPH::Mat44::sRotationTranslation(rest[i].rotation, Vec3(rest[i].position));
    if (link.parent < 0) continue;

    const auto& parent = rest[size_t(link.parent)];
    const auto anchor = parent.position + parent.rotation * to_jolt(link.anchor_parent);
    const auto child_anchor = rest[i].position + rest[i].rotation * to_jolt(link.anchor_child);
    const auto separation = (anchor - child_anchor).Length();
    if (separation > .0001f)
      utils::error{}("kinesis prototype doll joint '{}': bind anchors separated by {} m, limit 0.0001 m", link.name,
                     separation);

    if (link.hinge_sign != 0) {
      auto* hinge = new JPH::HingeConstraintSettings;
      hinge->mPoint1 = hinge->mPoint2 = anchor;
      hinge->mHingeAxis1 = hinge->mHingeAxis2 = link.hinge_sign * Vec3::sAxisZ();
      hinge->mNormalAxis1 = hinge->mNormalAxis2 = Vec3::sAxisY();
      hinge->mLimitsMin = 0;
      hinge->mLimitsMax = JPH::DegreesToRadians(link.limit_degrees);
      hinge->mMaxFrictionTorque = .8f;
      body.mToParent = hinge;
    } else {
      auto* swing = new JPH::SwingTwistConstraintSettings;
      swing->mPosition1 = swing->mPosition2 = anchor;
      swing->mTwistAxis1 = swing->mTwistAxis2 = i <= size_t(part::head) ? Vec3::sAxisY() : -Vec3::sAxisY();
      swing->mPlaneAxis1 = swing->mPlaneAxis2 = Vec3::sAxisX();
      swing->mNormalHalfConeAngle = swing->mPlaneHalfConeAngle = JPH::DegreesToRadians(link.limit_degrees);
      swing->mTwistMaxAngle = JPH::DegreesToRadians(link.twist_degrees);
      swing->mTwistMinAngle = -swing->mTwistMaxAngle;
      swing->mMaxFrictionTorque = 1.4f;
      body.mToParent = swing;
    }
  }

  // Плечи и бёдра в исходной позе пересекаются: соседние части друг с другом не сталкиваются.
  settings->DisableParentChildCollisions(rest_matrices.data());
  if (!settings->Stabilize())
    utils::error{}("kinesis prototype doll: Jolt could not stabilize {} linked bodies", settings->mParts.size());
  settings->CalculateBodyIndexToConstraintIndex();
  settings->CalculateConstraintIndexToBodyIdxPair();
  return settings.GetPtr();
}

}
